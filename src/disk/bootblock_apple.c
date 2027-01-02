/*
 *  Copyright (C) 2006-2009  Anders Gavare.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright  
 *     notice, this list of conditions and the following disclaimer in the 
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE   
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  Apple bootblock handling.
 *
 *  TODO: This is just a quick hack skeleton. Doesn't really work yet.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diskimage.h"
#include "misc.h"


/*
 *  apple_load_bootblock():
 *
 *  Try to load a kernel from a disk image with an Apple Partition Table.
 *
 *  TODO: This function uses too many magic offsets and so on; it should be
 *  cleaned up some day. See http://www.awprofessional.com/articles/
 *	article.asp?p=376123&seqNum=3&rl=1  for some info on the Apple
 *  partition format.
 *
 *  Returns 1 on success, 0 on failure.
 */
int apple_load_bootblock(struct machine *m, struct cpu *cpu,
	int disk_id, int disk_type, int *n_loadp, char ***load_namesp)
{
	unsigned char buf[512];
	char name[33], type[33];
	uint32_t partnr, n_partitions = 1;
	int n_hfs_partitions = 0;

	/*  Each entry of the partition map is a block, from block 1 on:  */
	for (partnr = 0; partnr < n_partitions; partnr ++) {
		uint32_t start, length;

		if (!diskimage_access(m, disk_id, disk_type, 0,
		    512 * ((off_t) partnr + 1), buf, sizeof(buf))) {
			fatal_error(SUBSYS_DISK, "bootblock_apple", "apple_load_bootblock: couldn't read the disk "
			    "image. Aborting.\n");
			return 0;
		}

		if (buf[0] != 'P' || buf[1] != 'M') {
			debugmsg(SUBSYS_DISK, "bootblock_apple", VERBOSITY_WARNING,
			    "the partition map has %u entries instead of %u",
			    (unsigned) partnr, (unsigned) n_partitions);
			break;
		}

		if (partnr == 0)
			n_partitions = ((uint32_t)buf[4] << 24) +
			    (buf[5] << 16) + (buf[6] << 8) + buf[7];
		start = ((uint32_t)buf[8] << 24) + (buf[9] << 16) +
		    (buf[10] << 8) + buf[11];
		length = ((uint32_t)buf[12] << 24) + (buf[13] << 16) +
		    (buf[14] << 8) + buf[15];

		/*  (Strings of 32 characters have no NUL.)  */
		memcpy(name, buf + 0x10, 32);
		memcpy(type, buf + 0x30, 32);
		name[32] = type[32] = '\0';

		debugmsg(SUBSYS_DISK, "bootblock_apple", VERBOSITY_DEBUG, "partition %u: '%s', type '%s', start %u, length %u\n",
		    (unsigned) partnr, name, type, (unsigned) start,
		    (unsigned) length);

		if (strcmp(type, "Apple_HFS") == 0) {
			n_hfs_partitions ++;
			// uint64_t hfs_start = 512 * start;
			// uint64_t hfs_length = 512 * length;
			// TODO.
		}
	}

	if (n_hfs_partitions == 0) {
		fatal_error(SUBSYS_DISK, "bootblock_apple", "Error: No HFS partition found! TODO\n");
		return 0;
	}
	if (n_hfs_partitions >= 2) {
		fatal_error(SUBSYS_DISK, "bootblock_apple", "Error: Too many HFS partitions found! TODO\n");
		return 0;
	}

	return 0;
}


