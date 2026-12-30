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

/** What the screen says in front of the entry of an image whose key goes to a real PC (HV_IP_PACKETS = 1). Behind the
 * entry nothing reaches the screen, so what to do about LINK NO PC stands there before it can happen:
 * ip_link_port_key() waits for a minute, and the stop behind it resets the machine after another one.
 * A chip that does not start (ip_net_start()), LINK NO RANDOM and LINK KEY HELD look the same there, some
 * of them without the first minute. Only the log has the name.
 * Lines as long as those of link_advice(). */
static const char link_wait_text[] =
    "Waiting up to a minute for the second PC, which gets its key over the network\r\n"
    "cable now. If nothing goes on here, the second PC has not answered, or this\r\n"
    "PC's own network port has not started. Windows is not started then.\r\n"
    "What to do: start hvorder.py on the second PC, and look at the cable and at\r\n"
    "the addresses in hvlink.txt. This PC resets itself within about two minutes\r\n"
    "and then tries again.\r\n"
#if HV_UNIT_PORT /* the unit starts in front of the port, so a stop of it has no text over the cable */
    "If the cable and the addresses are right, this PC may have failed to switch on\r\n"
    "the protection of its memory from devices (IOMMU). It looks the same here.\r\n"
#endif
    ;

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
