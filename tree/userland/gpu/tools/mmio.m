/*
 * mmio — read (or write) one 32-bit register at an absolute physical address
 * through the GPU driver's kHakiosMmio selector.
 *
 *   mmio 0x140213a4                read one
 *   mmio 0x14004f40 0x14004f4c ...  read several, in the order given
 *   mmio --write 0x14004f40 0xfeb90000
 *
 * Written for working out where the display engine reads its picture from:
 * LARB's port 9 NONSEC_CON says whether that path goes through the display
 * IOMMU, MMSYS_OVL_CON says whether OVL0/1 feed 4/6 through the cascade,
 * OVL4/6's own l0 registers say where the picture is, and DSI0's frame timing
 * says when a new frame begins. Reading them beats rebuilding the kernel for
 * every one.
 */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define kHakiosMmio 0x80

struct hakios_mmio {
	uint64_t addr;
	uint32_t value;
	uint32_t write;
};

static io_connect_t
openGpu(void)
{
	io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault,
	    IOServiceMatching("HakiosMali610"));
	io_connect_t conn = 0;

	if (service == 0) {
		fprintf(stderr, "mmio: no HakiosMali610 service\n");
		return 0;
	}
	if (IOServiceOpen(service, mach_task_self(), 0, &conn) != KERN_SUCCESS) {
		fprintf(stderr, "mmio: IOServiceOpen failed\n");
		IOObjectRelease(service);
		return 0;
	}
	IOObjectRelease(service);
	return conn;
}

static int
one(io_connect_t conn, const char *text, int write, uint32_t value)
{
	char *end = NULL;
	unsigned long long addr = strtoull(text, &end, 0);
	struct hakios_mmio in = { .addr = addr, .value = value, .write = (uint32_t) write };
	struct hakios_mmio out = { 0 };
	size_t outSize = sizeof(out);
	kern_return_t kr;

	if (end == text || *end != '\0') {
		fprintf(stderr, "mmio: not a number: %s\n", text);
		return 1;
	}
	kr = IOConnectCallStructMethod(conn, kHakiosMmio, &in, sizeof(in), &out, &outSize);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "mmio: %#llx: kr %#x\n", addr, kr);
		return 1;
	}
	if (write) {
		printf("mmio: %#010llx <- %#010x (reads %#010x)\n", addr, value, out.value);
	} else {
		printf("mmio: %#010llx = %#010x\n", addr, out.value);
	}
	return 0;
}

int
main(int argc, char **argv)
{
	io_connect_t conn;
	int write = 0, first = 1, status = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: mmio <addr> [addr...]\n"
		    "       mmio --write <addr> <value>\n");
		return 2;
	}
	if (strcmp(argv[1], "--write") == 0) {
		if (argc != 4) {
			fprintf(stderr, "mmio: --write takes an address and a value\n");
			return 2;
		}
		write = 1;
		first = 2;
	}
	conn = openGpu();
	if (conn == 0) {
		return 1;
	}
	if (write) {
		unsigned long long value = strtoull(argv[3], NULL, 0);

		status = one(conn, argv[2], 1, (uint32_t) value);
	} else {
		for (int i = first; i < argc; i++) {
			status |= one(conn, argv[i], 0, 0);
		}
	}
	IOServiceClose(conn);
	return status;
}
