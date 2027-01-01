/*
 *  Unit test of the machines whose setup isn't finished (src/machines/
 *  machine_sgi.c and machine_pmax.c): gxemul must exit with an error message,
 *  and not with abort().
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;


/*  Sets up the machine in a process of its own, and returns what it printed and
    its exit status:  */
static int setup(const char *type_name, const char *subtype_name, char *text,
	size_t size)
{
	char type[20], subtype[20];
	char *files[1] = { strdup(
	    "0x80200000:0:0x80200000:test/FileLoader_NonsenseFile") };
	int fd[2], status = -1;
	size_t n = 0;
	ssize_t res;
	pid_t pid;

	strlcpy(type, type_name, sizeof(type));
	strlcpy(subtype, subtype_name, sizeof(subtype));
	CHECK(pipe(fd) == 0);
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		struct emul *emul = emul_new(NULL);
		struct machine *m = emul_add_machine(emul, NULL);

		dup2(fd[1], STDOUT_FILENO);
		dup2(fd[1], STDERR_FILENO);
		if (!machine_name_to_type(type, subtype, &m->machine_type,
		    &m->machine_subtype))
			_exit(100);
		m->prom_emulation = 1;
		emul_machine_setup(m, 1, files, 0, NULL);
		_exit(101);
	}
	close(fd[1]);
	while (n < size - 1 && (res = read(fd[0], text + n, size - 1 - n)) > 0)
		n += res;
	text[n] = '\0';
	close(fd[0]);
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	return status;
}

static void check(const char *type, const char *subtype)
{
	char text[10000];
	int status = setup(type, subtype, text, sizeof(text));

	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1);
	CHECK(strstr(text, "implemented: ") != NULL);
}


int main(void)
{
	global_settings = settings_new();
	debugmsg_init();
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	check("sgi", "ip20");
	check("sgi", "ip22");
	check("sgi", "ip24");
	check("decstation", "maxine");

	return unit_result();
}
