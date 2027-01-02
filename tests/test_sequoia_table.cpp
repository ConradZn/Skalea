// Runs the kext's page patcher over every page of the local dyld shared cache,
// as onCsValidatePage would, and expects exactly the generated pages to change.
//
//   clang++ -std=c++14 -O2 -Wall -Wextra -Isrc tests/test_sequoia_table.cpp -o build/test_sequoia_table
//   build/test_sequoia_table

#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sequoia_patch.hpp"

#define CACHE "/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h"

// With Skalea loaded the cache reads back patched. Entries of this table that are
// running are undone; one that has changed since it was booted shows up below as
// applied 0 times.
static size_t restore(uint8_t *page, int file, uint64_t number) {
	size_t count = 0;
	for (size_t i = 0; i < kSequoiaEntryCount; ++i) {
		const SequoiaPatch &p = kSequoiaPatches[i];
		if (p.page == number && p.file == file &&
		    memcmp(page + p.off, kSequoiaBytes + p.dataPos, p.len) == 0) {
			memcpy(page + p.off, kSequoiaBytes + p.checkPos + (p.off - p.checkOff), p.len);
			++count;
			continue;
		}
		// A cave (zeros on disk) that is still not empty holds the one of an older
		// running table.
		if (p.page == number && p.file == file) {
			const uint8_t *original = kSequoiaBytes + p.checkPos + (p.off - p.checkOff);
			bool cave = true;
			for (size_t k = 0; k < p.len; ++k)
				cave &= original[k] == 0;
			if (cave && memcmp(page + p.off, original, p.len) != 0) {
				memset(page + p.off, 0, p.len);
				++count;
			}
		}
	}
	return count;
}

int main() {
	static bool applied[kSequoiaEntryCount];
	static unsigned hits[kSequoiaEntryCount];
	size_t pages = 0, changed = 0, live = 0;

	for (int file = 0;; ++file) {
		char path[sizeof(CACHE) + 8];
		snprintf(path, sizeof(path), file ? CACHE ".%02d" : CACHE, file);
		const int fd = open(path, O_RDONLY);
		if (fd < 0) {
			assert(file > 0);
			break;
		}
		struct stat st;
		assert(fstat(fd, &st) == 0);
		auto *map = static_cast<const uint8_t *>(mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0));
		assert(map != MAP_FAILED);

		for (off_t off = 0; off + 0x1000 <= st.st_size; off += 0x1000, ++pages) {
			uint8_t page[0x1000], original[0x1000];
			memcpy(page, map + off, sizeof(page));
			live += restore(page, file, static_cast<uint64_t>(off) >> 12);
			memcpy(original, page, sizeof(original));
			memset(applied, 0, sizeof(applied));
			if (!sequoiaApply(page, static_cast<uint64_t>(off) >> 12, applied))
				continue;
			++changed;

			uint8_t expected[0x1000];
			memcpy(expected, original, sizeof(expected));
			for (size_t i = 0; i < kSequoiaEntryCount; ++i) {
				if (!applied[i])
					continue;
				const SequoiaPatch &p = kSequoiaPatches[i];
				assert(p.file == file && p.page == static_cast<uint64_t>(off) >> 12);
				assert(p.off + p.len <= 0x1000 && p.checkOff + p.checkLen <= 0x1000);
				memcpy(expected + p.off, kSequoiaBytes + p.dataPos, p.len);
				++hits[i];
			}
			assert(memcmp(page, expected, sizeof(page)) == 0);

			// A page that is validated again must not be patched twice.
			uint8_t again[0x1000];
			memcpy(again, page, sizeof(again));
			sequoiaApply(again, static_cast<uint64_t>(off) >> 12, applied);
			assert(memcmp(again, page, sizeof(again)) == 0);
		}
		munmap(const_cast<uint8_t *>(map), st.st_size);
		close(fd);
	}

	for (size_t i = 0; i < kSequoiaEntryCount; ++i) {
		if (hits[i] != 1) {
			printf("entry %zu (page 0x%x file %u) applied %u times\n", i,
			       kSequoiaPatches[i].page, kSequoiaPatches[i].file, hits[i]);
			return 1;
		}
	}
	if (live)
		printf("note: %zu running patches were undone first\n", live);
	printf("ok: %zu pages scanned, %zu patched, %zu entries in %zu groups\n",
	       pages, changed, kSequoiaEntryCount, kSequoiaGroupCount);
	return 0;
}
