/** @file The in-place hypervisor copies its own loaded image into memory that
 * the operating system leaves alone, and makes the copy run there.
 *
 * Why a copy: an application's image is freed when it returns, and loader
 * memory is the operating system's after ExitBootServices (UEFI 2.11, physical
 * pp. 280 and 236-237).
 *
 * The image is PE32+ for x64, as link.exe writes it. The firmware has loaded it
 * and applied its base relocations for the address it runs at, so each place
 * the relocation table names holds an address inside the running image. The
 * copy needs the same places moved by the distance between the two. What the
 * header says as ImageBase is not used: a firmware may or may not update it.
 *
 * Rule for the rest of the program: at the time of the copy no other variable
 * may hold an address inside the image. The table does not name it, and the
 * copy would point back into memory that is soon the operating system's. A place
 * the table does name, but that was given another value at run time, is refused.
 *
 * Pure: no firmware call, no instruction of the machine. Every refusal is a
 * returned name; NULL is success. Host test: lab/tests/ip_image_test.c. */
#ifndef HV_IP_IMAGE_H
#define HV_IP_IMAGE_H
#include <stdint.h>

/** What the copy needs of the headers. Offsets are from the image's first byte
 * as it lies in memory (RVA). */
typedef struct {
    uint32_t bytes;       /**< SizeOfImage: headers and all sections, a multiple of 4 KiB */
    uint32_t reloc;       /**< the base relocation table */
    uint32_t reloc_bytes; /**< its size, not 0 */
    uint32_t sections;    /**< the section table: `section_count` rows of 40 bytes */
    uint32_t section_count;
} IpImage;

/** What a page of the hypervisor may be used for. Reading is always allowed.
 * IpMapUncached goes with IpMapWrite only and is for a device, see ip_host_map(). */
enum { IpMapRead = 0, IpMapWrite = 1, IpMapExec = 2, IpMapUncached = 4 };

static inline uint16_t ip_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t ip_le32(const uint8_t *p) { return (uint32_t)ip_le16(p) | (uint32_t)ip_le16(p + 2) << 16; }
static inline uint64_t ip_le64(const uint8_t *p) { return (uint64_t)ip_le32(p) | (uint64_t)ip_le32(p + 4) << 32; }
static inline void ip_put64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/** Read the headers of a loaded image.
 * @param image  its first byte in memory.
 * @param loaded bytes the firmware says it loaded there; nothing beyond is read.
 * @param out    written on success only.
 * @return NULL; "IMAGE HEADER": not a PE32+ image for x64, or it does not fit
 *         into `loaded`; "IMAGE RELOCATIONS": linked without a relocation table,
 *         or the table is not inside the image; "IMAGE SECTION": one that does not
 *         begin on a page of its own, leaves the image, or is both writable and
 *         executable. */
static inline const char *ip_image_parse(const uint8_t *image, uint64_t loaded, IpImage *out)
{
    enum { IpPeOptional = 24, IpPeDirectories = 112, IpPeRelocDirectory = 5 };
    if (!image || loaded < 0x40 || image[0] != 'M' || image[1] != 'Z') return "IMAGE HEADER";
    const uint64_t nt = ip_le32(image + 0x3c);
    const uint64_t directory = nt + IpPeOptional + IpPeDirectories + 8 * IpPeRelocDirectory;
    if (directory + 8 > loaded) return "IMAGE HEADER";
    const uint8_t *pe = image + nt, *optional = pe + IpPeOptional;
    if (pe[0] != 'P' || pe[1] != 'E' || pe[2] || pe[3] || ip_le16(pe + 4) != 0x8664 || ip_le16(optional) != 0x20b)
        return "IMAGE HEADER";
    const uint32_t bytes = ip_le32(optional + 56);
    if (!bytes || (bytes & 0xfff) || bytes > loaded || directory + 8 > bytes) return "IMAGE HEADER";
    if (ip_le16(pe + 20) < IpPeDirectories + 8 * (IpPeRelocDirectory + 1) || ip_le32(optional + 108) <= IpPeRelocDirectory)
        return "IMAGE RELOCATIONS";
    const uint32_t reloc = ip_le32(image + directory), reloc_bytes = ip_le32(image + directory + 4);
    if (!reloc || !reloc_bytes || reloc >= bytes || reloc_bytes > bytes - reloc) return "IMAGE RELOCATIONS";
    const uint64_t sections = nt + IpPeOptional + ip_le16(pe + 20);
    const uint32_t count = ip_le16(pe + 6);
    if (!count || sections + 40ull * count > bytes) return "IMAGE SECTION";
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *s = image + sections + 40ull * i;
        const uint32_t size = ip_le32(s + 8), at = ip_le32(s + 12), kind = ip_le32(s + 36);
        if (!at || (at & 0xfff) || at >= bytes || size > bytes - at || (kind >> 29 & 5) == 5) return "IMAGE SECTION";
    }
    out->bytes = bytes;
    out->reloc = reloc;
    out->reloc_bytes = reloc_bytes;
    out->sections = (uint32_t)sections;
    out->section_count = count;
    return 0;
}

/** The rights of the 4 KiB page at offset `rva` of the image, from the section it
 * belongs to: bit 29 of the characteristics is execute, bit 31 is write. The
 * headers, and a page of no section, can only be read. */
static inline unsigned ip_image_rights(const uint8_t *image, const IpImage *im, uint32_t rva)
{
    for (uint32_t i = 0; i < im->section_count; ++i) {
        const uint8_t *s = image + im->sections + 40ull * i;
        const uint32_t at = ip_le32(s + 12), kind = ip_le32(s + 36);
        if (rva < at || rva - at >= ((ip_le32(s + 8) + 0xfffu) & ~0xfffu)) continue;
        return (kind >> 31 ? IpMapWrite : 0u) | (kind >> 29 & 1 ? IpMapExec : 0u);
    }
    return IpMapRead;
}

/** Copy the image and move every address the relocation table names.
 *
 * The table is a row of blocks: page offset, block size with these 8 bytes, then
 * 16-bit entries with the kind in bits 15:12 and the offset in the page in 11:0.
 * Kind 0 fills a block up, kind 10 is a 64-bit address. x64 code of ml64 and cl
 * has no other; another one is refused.
 *
 * @param to    im->bytes writable bytes, apart from the image.
 * @param from  the running image, which is only read.
 * @param base  the address at which `from` runs: what its addresses refer to.
 * @param at    the address at which the copy will run. Firmware and hypervisor
 *              map memory one to one, so there `base` and `at` are the two
 *              pointers; a host test gives others.
 * @return NULL with the copy ready to run; "RELOCATION BLOCK": a block that does
 *         not fit into the table; "RELOCATION KIND"; "RELOCATION PLACE": outside
 *         the image; "RELOCATION VALUE": the place does not hold an address of the
 *         running image. After a refusal the copy must not run. */
static inline const char *ip_image_copy(uint8_t *to, const uint8_t *from, const IpImage *im,
                                        uint64_t base, uint64_t at)
{
    /* volatile: without a C runtime this must not become a call of memcpy. */
    { volatile uint8_t *d = to; for (uint32_t i = 0; i < im->bytes; ++i) d[i] = from[i]; }
    for (uint32_t block = 0; block < im->reloc_bytes;) {
        const uint8_t *b = from + im->reloc + block;
        const uint32_t left = im->reloc_bytes - block;
        if (left < 8) return "RELOCATION BLOCK";
        const uint32_t page = ip_le32(b), size = ip_le32(b + 4);
        if (size < 8 || (size & 1) || size > left) return "RELOCATION BLOCK";
        for (uint32_t e = 8; e < size; e += 2) {
            const uint16_t entry = ip_le16(b + e);
            if (entry >> 12 == 0) continue;
            if (entry >> 12 != 10) return "RELOCATION KIND";
            const uint64_t place = (uint64_t)page + (entry & 0xfffu);
            if (place + 8 > im->bytes) return "RELOCATION PLACE";
            const uint64_t value = ip_le64(from + place);
            /* The address just behind the image is one too: the end of its last object. */
            if (value - base > im->bytes) return "RELOCATION VALUE";
            ip_put64(to + place, value - base + at);
        }
        block += size;
    }
    return 0;
}
#endif
