/*
 *  Unit tests for Phase 4 live runtime switching:
 *    - net_switch_backend() across NAT, Isolated, UDP, L2TPv3, and custom NAT
 *      while preserving attached guest NICs
 *    - Floppy removable media (diskimage_is_removable / load / eject)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "diskimage.h"
#include "emul.h"
#include "machine.h"
#include "machine_config.h"
#include "memory.h"
#include "misc.h"
#include "net.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;


static void test_live_net_switching(void)
{
	struct emul *emul = emul_new(NULL);
	struct net *net;
	struct nic_data nic;
	struct host_net_profile p;
	char status[160];
	char *err = NULL;
	unsigned long gen0;

	/*  Start in standard NAT with one attached guest NIC:  */
	net = net_init(emul, NET_INIT_FLAG_GATEWAY, NULL,
	    "10.0.0.0", 8, "10.0.0.254", NULL, 0, 0, NULL);
	CHECK(net != NULL);
	if (net == NULL)
		return;

	memset(&nic, 0, sizeof(nic));
	nic.mac_address[0] = 0x08;
	nic.mac_address[1] = 0x00;
	nic.mac_address[2] = 0x11;
	nic.mac_address[3] = 0x22;
	nic.mac_address[4] = 0x33;
	nic.mac_address[5] = 0x44;
	net_add_nic(net, &nic);
	CHECK_EQ(net->n_nics, 1);
	CHECK(net->gateway);

	net_status_string(net, status, sizeof(status));
	CHECK(strstr(status, "NAT (10.0.0.0/8)") != NULL);

	/*  1. Switch to Isolated (disconnected):  */
	gen0 = net_config_generation;
	host_net_profile_init(&p);
	machine_config_set(&p.id, "isolated");
	p.disconnected = true;
	CHECK(net_switch_backend(net, &p, &err));
	CHECK(err == NULL);
	CHECK(!net->gateway);
	CHECK(net->tapdev == NULL);
	CHECK_EQ(net->local_port_socket, -1);
	CHECK(net->remote_nets == NULL);
	CHECK_EQ(net->n_nics, 1);
	CHECK(net->nic_data[0] == &nic);
	CHECK(net_config_generation == gen0 + 1);
	net_status_string(net, status, sizeof(status));
	CHECK(strstr(status, "Isolated") != NULL);
	host_net_profile_free(&p);

	/*  2. Switch to UDP (ephemeral local port + loopback remote):  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "cluster-udp");
	p.net_udp.enabled = true;
	p.net_udp.local_port = 0;
	machine_config_add_string(&p.net_udp.n_remotes, &p.net_udp.remotes,
	    "127.0.0.1:15999");
	CHECK(net_switch_backend(net, &p, &err));
	CHECK(err == NULL);
	CHECK(!net->gateway);
	CHECK(net->local_port_socket >= 0);
	CHECK(net->local_port > 0);
	CHECK(net->remote_nets != NULL);
	CHECK(!net->l2tp);
	CHECK_EQ(net->n_nics, 1);
	CHECK(net->nic_data[0] == &nic);
	net_status_string(net, status, sizeof(status));
	CHECK(strstr(status, "UDP :") != NULL);
	host_net_profile_free(&p);

	/*  3. Switch to L2TPv3 (ephemeral local port + session + cookie):  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "cluster-l2tp");
	p.net_l2tp.enabled = true;
	p.net_l2tp.local_port = 0;
	machine_config_add_string(&p.net_l2tp.n_remotes, &p.net_l2tp.remotes,
	    "127.0.0.1:17099");
	p.net_l2tp_session = 99;
	machine_config_set(&p.net_l2tp_cookie, "0123456789abcdef");
	p.net_l2tp_counter = true;
	CHECK(net_switch_backend(net, &p, &err));
	CHECK(err == NULL);
	CHECK(net->l2tp);
	CHECK_EQ(net->l2tp_session, 99);
	CHECK_EQ(net->l2tp_cookie_len, 8);
	CHECK(net->local_port_socket >= 0);
	CHECK_EQ(net->n_nics, 1);
	net_status_string(net, status, sizeof(status));
	CHECK(strstr(status, "L2TPv3 :") != NULL);
	host_net_profile_free(&p);

	/*  4. Switch to custom NAT subnet:  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "lab-nat");
	p.net_nat = true;
	machine_config_set(&p.net_nat_net, "192.168.77.0/24");
	machine_config_set(&p.net_nat_gateway, "192.168.77.1");
	CHECK(net_switch_backend(net, &p, &err));
	CHECK(err == NULL);
	CHECK(net->gateway);
	CHECK(!net->l2tp);
	CHECK_EQ(net->local_port_socket, -1);
	CHECK_EQ(net->netmask_ipv4_len, 24);
	CHECK_EQ(net->gateway_ipv4_addr[0], 192);
	CHECK_EQ(net->gateway_ipv4_addr[1], 168);
	CHECK_EQ(net->gateway_ipv4_addr[2], 77);
	CHECK_EQ(net->gateway_ipv4_addr[3], 1);
	CHECK_EQ(net->n_nics, 1);
	CHECK(net->nic_data[0] == &nic);
	net_status_string(net, status, sizeof(status));
	CHECK(strstr(status, "NAT (192.168.77.0/24)") != NULL);
	host_net_profile_free(&p);

	/*  5. Invalid profile fails cleanly without tearing down active NAT:  */
	host_net_profile_init(&p);
	p.net_tap = true;	/*  empty tapdev -> invalid  */
	CHECK(!net_switch_backend(net, &p, &err));
	CHECK(err != NULL);
	free(err);
	err = NULL;
	CHECK(net->gateway);
	CHECK_EQ(net->n_nics, 1);
	host_net_profile_free(&p);
}


static void test_floppy_removable_media(void)
{
	struct emul *emul = emul_new(NULL);
	struct machine *m = emul_add_machine(emul, "flp_test");
	char flp1[64] = "/tmp/gxemul-flp1-XXXXXX";
	char flp2[64] = "/tmp/gxemul-flp2-XXXXXX";
	int fd1, fd2;
	char name[40], err[128];
	struct diskimage *d;

	fd1 = mkstemp(flp1);
	fd2 = mkstemp(flp2);
	CHECK(fd1 >= 0 && fd2 >= 0);
	if (fd1 >= 0) {
		CHECK(ftruncate(fd1, 1440 * 1024) == 0);
		close(fd1);
	}
	if (fd2 >= 0) {
		CHECK(ftruncate(fd2, 1440 * 1024) == 0);
		close(fd2);
	}

	/*  Empty floppy drive can be added, is removable, and loads/ejects:  */
	CHECK(diskimage_add(m, "0f:") >= 0);
	d = m->first_diskimage;
	CHECK(d != NULL);
	if (d != NULL) {
		CHECK(diskimage_is_removable(d));
		CHECK(d->no_medium);
		diskimage_device_name(d, name, sizeof(name));
		CHECK(strcmp(name, "Floppy 0") == 0);

		CHECK(diskimage_load_medium(d, flp1, err, sizeof(err)));
		CHECK(!d->no_medium);
		CHECK_EQ(d->total_size, 1440 * 1024);

		CHECK(diskimage_load_medium(d, flp2, err, sizeof(err)));
		CHECK(!d->no_medium);
		CHECK(strcmp(d->fname, flp2) == 0);

		diskimage_eject_medium(d);
		CHECK(d->no_medium);
	}

	remove(flp1);
	remove(flp2);
}


int main(void)
{
	global_settings = settings_new();
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	test_live_net_switching();
	test_floppy_removable_media();

	return unit_result();
}
