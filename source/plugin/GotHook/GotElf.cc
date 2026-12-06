// ARM64 ELF/APS2 parsing; adapted from the existing LSPlt/xHook-based parser.
#include "GotHookInternal.h"
#include <string.h>
#include <sys/mman.h>
#include <limits.h>
#ifndef DT_ANDROID_RELA
#define DT_ANDROID_RELA 0x60000011
#define DT_ANDROID_RELASZ 0x60000012
#endif
namespace dobby_got {
bool add(uintptr_t a, uintptr_t b, uintptr_t *out) { return !__builtin_add_overflow(a, b, out); }
bool Image::contains(uintptr_t addr, size_t size, int prot) const {
  uintptr_t end;
  if (!size || !add(addr, size, &end)) return false;
  for (auto r : loads) if (addr >= r.begin && end <= r.end && (r.prot & prot) == prot) return true;
  return false;
}
bool Image::same(const Image &o) const {
  if (bias != o.bias || phdr != o.phdr || strcmp(path, o.path) || headers.size() != o.headers.size()) return false;
  for (size_t i = 0; i < headers.size(); ++i)
    if (memcmp(&headers[i], &o.headers[i], sizeof(Elf64_Phdr))) return false;
  return true;
}
int init_image(const dl_phdr_info &info, Image *out) {
  if (!info.dlpi_phdr || !info.dlpi_phnum || info.dlpi_phnum > 1024 || !info.dlpi_name ||
      strlen(info.dlpi_name) >= sizeof(out->path)) return kElf;
  Image img;
  img.bias = info.dlpi_addr; img.phdr = info.dlpi_phdr;
  strcpy(img.path, info.dlpi_name);
  for (size_t i = 0; i < info.dlpi_phnum; ++i) {
    Elf64_Phdr h;
    if (!read_memory((uintptr_t)(info.dlpi_phdr + i), &h, sizeof(h))) return kElf;
    img.headers.push_back(h);
    if (h.p_type != PT_LOAD || !h.p_memsz) continue;
    uintptr_t begin, end;
    if (!add(img.bias, h.p_vaddr, &begin) || !add(begin, h.p_memsz, &end) || h.p_filesz > h.p_memsz) return kElf;
    int prot = ((h.p_flags & PF_R) ? PROT_READ : 0) | ((h.p_flags & PF_W) ? PROT_WRITE : 0) |
               ((h.p_flags & PF_X) ? PROT_EXEC : 0);
    img.loads.push_back({begin, end, prot});
  }
  if (img.loads.empty()) return kElf;
  if (!img.contains((uintptr_t)img.phdr, img.headers.size() * sizeof(Elf64_Phdr), PROT_READ)) return kElf;
  bool header_ok = false;
  for (auto h : img.headers) {
    if (h.p_type != PT_LOAD || h.p_offset || h.p_filesz < sizeof(Elf64_Ehdr)) continue;
    uintptr_t address;
    if (!add(img.bias, h.p_vaddr, &address)) return kElf;
    Elf64_Ehdr eh;
    if (!img.contains(address, sizeof(eh), PROT_READ) || !read_memory(address, &eh, sizeof(eh))) return kElf;
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_ident[EI_DATA] != ELFDATA2LSB || eh.e_machine != EM_AARCH64 ||
        eh.e_version != EV_CURRENT || (eh.e_type != ET_DYN && eh.e_type != ET_EXEC)) return kElf;
    header_ok = true; break;
  }
  if (!header_ok) return kElf;
  *out = std::move(img); return 0;
}
namespace {
struct Cursor {
  const uint8_t *data; size_t size, pos = 0;
  bool next(int64_t *out) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 10; ++i) {
      if (pos >= size) return false;
      uint8_t b = data[pos++];
      if (i == 9) {
        if (b != 0 && b != 0x7f) return false;
        if (b == 0x7f) value |= uint64_t(1) << 63;
        *out = (int64_t)value; return true;
      }
      unsigned shift = i * 7;
      value |= uint64_t(b & 127) << shift;
      if (!(b & 128)) {
        shift += 7;
        if (b & 64) value |= ~uint64_t(0) << shift;
        *out = (int64_t)value; return true;
      }
    }
    return false;
  }
};
struct Reader {
  const Image &image;
  template<class T> bool get(uintptr_t addr, T *out) const {
    return image.contains(addr, sizeof(T), PROT_READ) && read_memory(addr, out, sizeof(T));
  }
};
}
int decode_aps2(const uint8_t *data, size_t size, dobby::vector<Relocation> *out) {
  if (!data || size < 4 || memcmp(data, "APS2", 4) || size > (1u << 26)) return kElf;
  Cursor c{data, size, 4};
  int64_t total, offset, addend = 0;
  if (!c.next(&total) || !c.next(&offset) || total < 0 || (uint64_t)total > kMaxRecords || offset < 0) return kElf;
  dobby::vector<Relocation> records;
  for (int64_t n = 0; n < total;) {
    int64_t count, flags, delta = 0, info = 0, value;
    if (!c.next(&count) || !c.next(&flags) || count <= 0 || count > total - n || flags < 0 || (flags & ~15) ||
        ((flags & 4) && !(flags & 8))) return kElf;
    if ((flags & 2) && !c.next(&delta)) return kElf;
    if ((flags & 1) && !c.next(&info)) return kElf;
    if ((flags & 4) && (!c.next(&value) || __builtin_add_overflow(addend, value, &addend))) return kElf;
    if (!(flags & 8)) addend = 0;
    for (int64_t i = 0; i < count; ++i, ++n) {
      if (!(flags & 2) && !c.next(&delta)) return kElf;
      if (__builtin_add_overflow(offset, delta, &offset) || offset < 0) return kElf;
      if (!(flags & 1) && !c.next(&info)) return kElf;
      if ((flags & 8) && !(flags & 4) && (!c.next(&value) || __builtin_add_overflow(addend, value, &addend))) return kElf;
      records.push_back({(uint64_t)offset, (uint64_t)info, addend});
    }
  }
  if (c.pos != size) return kElf;
  *out = std::move(records); return 0;
}
int find_slots(const Image &image, const char *name, dobby::vector<uintptr_t> *out) {
  Reader r{image};
  uintptr_t dynamic = 0; size_t dynamic_size = 0;
  for (auto h : image.headers) if (h.p_type == PT_DYNAMIC) {
    if (dynamic || !add(image.bias, h.p_vaddr, &dynamic)) return kElf;
    dynamic_size = h.p_memsz;
  }
  if (!dynamic || !dynamic_size || dynamic_size % sizeof(Elf64_Dyn) ||
      dynamic_size / sizeof(Elf64_Dyn) > kMaxRecords || !image.contains(dynamic, dynamic_size, PROT_READ)) return kElf;
  uintptr_t strings = 0, symbols = 0, rela = 0, plt = 0, packed = 0, hash = 0, gnu = 0;
  size_t strsize = 0, relasz = 0, pltsz = 0, packsz = 0;
  bool ended = false; uint64_t syment = sizeof(Elf64_Sym), relaent = sizeof(Elf64_Rela), plttype = DT_RELA;
  for (size_t i = 0; i < dynamic_size / sizeof(Elf64_Dyn); ++i) {
    Elf64_Dyn d;
    if (!r.get(dynamic + i * sizeof(d), &d)) return kElf;
    if (d.d_tag == DT_NULL) { ended = true; break; }
    uintptr_t *target = nullptr;
    switch (d.d_tag) {
      case DT_STRTAB: target = &strings; break;
      case DT_SYMTAB: target = &symbols; break;
      case DT_RELA: target = &rela; break;
      case DT_JMPREL: target = &plt; break;
      case DT_ANDROID_RELA: target = &packed; break;
      case DT_HASH: target = &hash; break;
      case DT_GNU_HASH: target = &gnu; break;
      case DT_STRSZ: strsize = d.d_un.d_val; break;
      case DT_RELASZ: relasz = d.d_un.d_val; break;
      case DT_PLTRELSZ: pltsz = d.d_un.d_val; break;
      case DT_ANDROID_RELASZ: packsz = d.d_un.d_val; break;
      case DT_SYMENT: syment = d.d_un.d_val; break;
      case DT_RELAENT: relaent = d.d_un.d_val; break;
      case DT_PLTREL: plttype = d.d_un.d_val; break;
      default: break;
    }
    if (target && (*target || !add(image.bias, d.d_un.d_ptr, target))) return kElf;
  }
  if (!ended || syment != sizeof(Elf64_Sym) || relaent != sizeof(Elf64_Rela) ||
      (pltsz && plttype != DT_RELA) || !strings || !symbols || !strsize ||
      !image.contains(strings, strsize, PROT_READ)) return kElf;
  // Bound hash metadata even though imports are selected by relocation, not hash lookup.
  if (hash) {
    uint32_t buckets, chains;
    if (!r.get(hash, &buckets) || !r.get(hash + 4, &chains) || !buckets || !chains ||
        buckets > kMaxRecords || chains > kMaxRecords ||
        !image.contains(hash, (size_t(buckets) + chains + 2) * 4, PROT_READ) ||
        !image.contains(symbols, size_t(chains) * sizeof(Elf64_Sym), PROT_READ)) return kElf;
  }
  if (gnu) {
    uint32_t meta[4];
    if (!image.contains(gnu, sizeof(meta), PROT_READ) || !read_memory(gnu, meta, sizeof(meta)) ||
        !meta[0] || !meta[2] || meta[0] > kMaxRecords || meta[1] > kMaxRecords || meta[2] > kMaxRecords || meta[3] >= 64 ||
        !image.contains(gnu, 16 + size_t(meta[2]) * 8 + size_t(meta[0]) * 4, PROT_READ)) return kElf;
  }
  dobby::vector<Relocation> records;
  auto scan = [&](uintptr_t address, size_t size, bool is_plt) -> bool {
    if (!size) return true;
    if (!address || size % sizeof(Elf64_Rela) || size / sizeof(Elf64_Rela) > kMaxRecords ||
        !image.contains(address, size, PROT_READ)) return false;
    for (size_t i = 0; i < size / sizeof(Elf64_Rela); ++i) {
      Elf64_Rela rel;
      if (!r.get(address + i * sizeof(rel), &rel)) return false;
      unsigned type = ELF64_R_TYPE(rel.r_info);
      if ((is_plt && type == R_AARCH64_JUMP_SLOT) || (!is_plt && (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_ABS64)))
        records.push_back({rel.r_offset, rel.r_info, rel.r_addend});
    }
    return true;
  };
  if (!scan(plt, pltsz, true) || !scan(rela, relasz, false)) return kElf;
  if (packsz) {
    if (!packed || packsz > (1u << 26) || !image.contains(packed, packsz, PROT_READ)) return kElf;
    dobby::vector<uint8_t> data(packsz);
    if (!read_memory(packed, data.data(), packsz)) return kElf;
    dobby::vector<Relocation> decoded;
    if (decode_aps2(data.data(), packsz, &decoded)) return kElf;
    for (auto rel : decoded) {
      auto type = ELF64_R_TYPE(rel.info);
      if (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_ABS64) records.push_back(rel);
    }
  }
  dobby::vector<uintptr_t> found;
  const size_t wanted = strlen(name);
  for (auto rel : records) {
    uintptr_t symaddr; uint64_t idx = ELF64_R_SYM(rel.info);
    if (idx > kMaxRecords || !add(symbols, idx * sizeof(Elf64_Sym), &symaddr)) return kElf;
    Elf64_Sym sym;
    if (!r.get(symaddr, &sym) || sym.st_name >= strsize) return kElf;
    size_t left = strsize - sym.st_name;
    if (wanted >= left) continue;
    bool match = true;
    for (size_t i = 0; i <= wanted; ++i) {
      char c;
      if (!r.get(strings + sym.st_name + i, &c)) return kElf;
      if (c != name[i]) { match = false; break; }
    }
    if (!match) continue;
    uintptr_t slot;
    if (!add(image.bias, rel.offset, &slot) || slot % sizeof(uintptr_t) ||
        !image.contains(slot, sizeof(uintptr_t), PROT_READ)) return kElf;
    bool duplicate = false;
    for (auto previous : found) if (previous == slot) duplicate = true;
    if (!duplicate) found.push_back(slot);
  }
  if (found.empty()) return kSymbol;
  *out = std::move(found); return 0;
}
}
