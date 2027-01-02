// macOS Sequoia: fixed byte patches generated from sequoia/*.py by
// scripts/gen_sequoia.py. Shared by the kext and tests/test_sequoia_table.cpp.

#pragma once

struct SequoiaPatch {
	uint32_t page;     // file offset of the shared cache page >> 12
	uint8_t file;      // subcache index, keeps equal page numbers apart
	uint16_t off;      // patch offset in the page
	uint16_t checkOff; // offset of the original bytes that must match
	uint16_t checkLen;
	uint16_t len;
	uint8_t group;
	uint32_t checkPos; // into kSequoiaBytes
	uint32_t dataPos;  // into kSequoiaBytes
};

#include "sequoia_24H232.inc"

// Patches one 4 KB page found at file offset number << 12 of some shared cache
// file. Every entry of a page must match before any of them is written.
static inline bool sequoiaApply(uint8_t *page, uint64_t number, bool *applied) {
	size_t lo = 0, hi = kSequoiaEntryCount;
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		if (kSequoiaPatches[mid].page < number)
			lo = mid + 1;
		else
			hi = mid;
	}

	bool modified = false;
	while (lo < kSequoiaEntryCount && kSequoiaPatches[lo].page == number) {
		bool match = true;
		size_t end = lo;
		for (; end < kSequoiaEntryCount && kSequoiaPatches[end].page == number &&
		       kSequoiaPatches[end].file == kSequoiaPatches[lo].file; ++end) {
			const SequoiaPatch &p = kSequoiaPatches[end];
			match = match && memcmp(page + p.checkOff, kSequoiaBytes + p.checkPos, p.checkLen) == 0;
		}
		for (size_t i = lo; match && i < end; ++i) {
			const SequoiaPatch &p = kSequoiaPatches[i];
			memcpy(page + p.off, kSequoiaBytes + p.dataPos, p.len);
			applied[i] = true;
			modified = true;
		}
		lo = end;
	}
	return modified;
}
