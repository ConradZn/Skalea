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

#include "sequoia_standalone.hpp"
#include "sequoia_24H232.inc"
#include "sequoia_24H350.inc"

// Everything that depends on the macOS build.
struct SequoiaTable {
	const char *build;
	const char *const *groups;
	size_t groupCount;
	const uint8_t *bytes;
	const SequoiaPatch *patches;
	size_t entryCount;
	size_t chunkCount;
	const StandaloneSite *sites; // kStandaloneSiteCount entries
};

#define SEQUOIA_TABLE(ns, sites) \
	{ns::kSequoiaBuild, ns::kSequoiaGroups, ns::kSequoiaGroupCount, ns::kSequoiaBytes, ns::kSequoiaPatches, \
	 ns::kSequoiaEntryCount, ns::kSequoiaChunkCount, sites}
static constexpr SequoiaTable kSequoiaTables[] = {
	SEQUOIA_TABLE(sequoia_24H232, kStandaloneSites),
	SEQUOIA_TABLE(sequoia_24H350, sequoia_24H350::kStandaloneSites),
};

static inline const SequoiaTable *sequoiaTable(const char *build) {
	for (const auto &t : kSequoiaTables)
		if (strcmp(build, t.build) == 0)
			return &t;
	return nullptr;
}

// Patches one 4 KB page found at file offset number << 12 of some shared cache
// file. Every entry of a page must match before any of them is written.
static inline bool sequoiaApply(const SequoiaTable &t, uint8_t *page, uint64_t number, bool *applied) {
	size_t lo = 0, hi = t.entryCount;
	while (lo < hi) {
		const size_t mid = (lo + hi) / 2;
		if (t.patches[mid].page < number)
			lo = mid + 1;
		else
			hi = mid;
	}

	bool modified = false;
	while (lo < t.entryCount && t.patches[lo].page == number) {
		bool match = true;
		size_t end = lo;
		for (; end < t.entryCount && t.patches[end].page == number &&
		       t.patches[end].file == t.patches[lo].file; ++end) {
			const SequoiaPatch &p = t.patches[end];
			match = match && memcmp(page + p.checkOff, t.bytes + p.checkPos, p.checkLen) == 0;
		}
		for (size_t i = lo; match && i < end; ++i) {
			const SequoiaPatch &p = t.patches[i];
			memcpy(page + p.off, t.bytes + p.dataPos, p.len);
			applied[i] = true;
			modified = true;
		}
		lo = end;
	}
	return modified;
}
