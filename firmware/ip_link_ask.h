/** @file The loader reads the address file of ip_link_file.h, \hvlink.txt on the volume that it came from itself
 * (DeviceHandle, p. 340). It does so before it allocates anything, so a refusal costs nothing.
 *
 * Included by ip_loader.c only, and only with HV_IP_PACKETS. Line, before a refusal:
 *   HV:IP:PACKETS:ADDRESSES:LINE=   the number of the line that is wrong; one more than there are lines: a name
 *                                   is missing; 0: the file is longer than IpLinkFileMost
 *
 * Page numbers are physical pages of UEFI 2.11. */
#ifndef HV_IP_LINK_ASK_H
#define HV_IP_LINK_ASK_H
#include "ip_link_file.h"

/** @param own        the volume this program came from.
 * @param cable,peer  as for ip_link_file().
 * @return NULL; "LINK NO ADDRESSES": there is no such file, or it cannot be read; "LINK ADDRESSES WRONG". */
static const char *link_addresses(EFI_BOOT_SERVICES *services, EFI_HANDLE own, IpUdpCable *cable, IpUdpPeer *peer)
{
    static EFI_GUID file_system = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    static CHAR16 path[] = L"\\hvlink.txt";
    static uint8_t text[IpLinkFileMost + 1]; /* a read ends at the end of the file (p. 558): one more says "longer" */
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    EFI_FILE_PROTOCOL *root = 0, *file = 0;
    UINTN bytes = sizeof text;
    if (services->HandleProtocol(own, &file_system, (void **)&fs) != EFI_SUCCESS || !fs ||
        fs->OpenVolume(fs, &root) != EFI_SUCCESS || !root) return "LINK NO ADDRESSES";
    const int opened = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS && file;
    const int good = opened && file->Read(file, &bytes, text) == EFI_SUCCESS;
    if (opened) file->Close(file);
    root->Close(root);
    if (!good) return "LINK NO ADDRESSES";
    const uint32_t line = bytes > IpLinkFileMost ? 0 : ip_link_file(text, (uint32_t)bytes, cable, peer);
    if (!line && bytes <= IpLinkFileMost) return 0;
    ip_field("HV:IP:PACKETS:ADDRESSES:LINE=", line); ip_out("\r\n");
    return "LINK ADDRESSES WRONG";
}
#endif
