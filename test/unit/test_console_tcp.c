/*
 *  Unit tests for live per-port serial TCP binding (console_list_ports,
 *  console_tcp_bind, console_tcp_unbind, console_tcp_disconnect_client)
 *  including simultaneous tee output to an attached output_sink (built-in
 *  terminal window) and a connected TCP client.
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;


static char sink_buf[256];
static size_t sink_len = 0;

static void test_sink(void *ctx, int ch)
{
	(void) ctx;
	if (sink_len + 1 < sizeof(sink_buf)) {
		sink_buf[sink_len++] = (char) ch;
		sink_buf[sink_len] = '\0';
	}
}


static int connect_loopback(int port)
{
	struct sockaddr_in sin;
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sin.sin_port = htons((uint16_t) port);
	if (connect(fd, (struct sockaddr *) &sin, sizeof(sin)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}


static void test_live_serial_tcp(void)
{
	struct emul *emul = emul_new(NULL);
	struct machine *m = emul_add_machine(emul, "serial_test");
	struct console_port_info ports[8];
	char err[200];
	unsigned char rx[128];
	int h, n, port, cfd;
	ssize_t nr;
	int tries;

	/*  Create a serial console slave handle with an attached window sink:  */
	h = console_start_slave(m, "scc_a", 1);
	CHECK(h > MAIN_CONSOLE);
	console_set_output_sink(h, test_sink, NULL, true);

	n = console_list_ports(m, ports, 8);
	CHECK_EQ(n, 1);
	CHECK_EQ(ports[0].handle, h);
	CHECK(strcmp(ports[0].name, "scc_a") == 0);
	CHECK(ports[0].has_window);
	CHECK(!ports[0].tcp_listening);
	CHECK(!ports[0].tcp_connected);

	/*  Bind to auto port (4000+):  */
	port = console_tcp_bind(h, 0, err, sizeof(err));
	CHECK(port >= 4000);
	n = console_list_ports(m, ports, 8);
	CHECK_EQ(n, 1);
	CHECK(ports[0].tcp_listening);
	CHECK_EQ(ports[0].tcp_port, port);
	CHECK(!ports[0].tcp_connected);

	/*  Connect TCP client and poll accept:  */
	cfd = connect_loopback(port);
	CHECK(cfd >= 0);
	for (tries = 0; tries < 20; tries++) {
		(void) console_charavail(h);
		n = console_list_ports(m, ports, 8);
		if (n == 1 && ports[0].tcp_connected)
			break;
		usleep(5000);
	}
	CHECK(ports[0].tcp_connected);

	/*  Output via console_putchar() must reach BOTH window sink AND TCP client:  */
	sink_len = 0;
	sink_buf[0] = '\0';
	console_putchar(h, 'O');
	console_putchar(h, 'K');
	CHECK(strcmp(sink_buf, "OK") == 0);

	/*  Read from TCP client (skipping initial 6-byte telnet negotiation):  */
	{
		struct timeval tv = { 1, 0 };
		size_t total = 0;
		bool saw_ok = false;

		setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		for (tries = 0; tries < 10 && !saw_ok; tries++) {
			nr = recv(cfd, rx + total, sizeof(rx) - total, 0);
			if (nr <= 0)
				break;
			total += (size_t) nr;
			for (size_t i = 0; i + 1 < total; i++)
				if (rx[i] == 'O' && rx[i + 1] == 'K')
					saw_ok = true;
		}
		CHECK(saw_ok);
	}

	/*  Input sent by TCP client arrives in console_readchar():  */
	{
		const char msg[] = "hi";
		CHECK(send(cfd, msg, 2, 0) == 2);
		for (tries = 0; tries < 20; tries++) {
			if (console_charavail(h) >= 2)
				break;
			usleep(5000);
		}
		CHECK(console_charavail(h) >= 2);
		CHECK_EQ(console_readchar(h), 'h');
		CHECK_EQ(console_readchar(h), 'i');
	}

	/*  Disconnect client keeps listener active:  */
	console_tcp_disconnect_client(h);
	n = console_list_ports(m, ports, 8);
	CHECK(ports[0].tcp_listening);
	CHECK(!ports[0].tcp_connected);
	close(cfd);

	/*  Unbind stops listener cleanly:  */
	console_tcp_unbind(h);
	n = console_list_ports(m, ports, 8);
	CHECK(!ports[0].tcp_listening);
	CHECK_EQ(ports[0].tcp_port, 0);

	/*  Invalid handle fails cleanly:  */
	CHECK_EQ(console_tcp_bind(MAIN_CONSOLE, 0, err, sizeof(err)), -1);
	CHECK_EQ(console_tcp_bind(9999, 0, err, sizeof(err)), -1);
}


int main(void)
{
	global_settings = settings_new();
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	test_live_serial_tcp();

	return unit_result();
}
