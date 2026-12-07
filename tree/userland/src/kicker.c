/*
 * kicker: end this run from inside the phone when nothing on the host can reach it.
 *
 * The daemon on the other end of the USB link answers on TCP, so getting a program onto the
 * phone and running it still works even when adb cannot see the device. libmini's reboot() is
 * the syscall Darwin uses for the same thing, so this costs nothing new.
 *
 *   kicker          restart (RB_AUTOBOOT)
 *   kicker halt     stop (RB_HALT)
 */

#include "mini.h"

int
main(int argc, char **argv, char **envp)
{
	int howto = 0;              /* RB_AUTOBOOT */

	(void)envp;
	if (argc > 1 && strcmp(argv[1], "halt") == 0) {
		howto = 0x800;          /* RB_HALT */
	}
	printf("kicker: reboot(howto %#x)\n", howto);
	(void)reboot(howto);
	printf("kicker: the call returned, so nothing happened\n");
	return 0;
}
