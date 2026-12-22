#ifndef HV_W01_FLASH_H
#define HV_W01_FLASH_H
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include "hv_sha256.h"
#include "../build/w01_pin.h"

#include "w01_memory.h"

_Static_assert(W01_SEC_GPA >= W01_CODE_GPA && W01_SEC_GPA < W01_RESET_GPA &&
               W01_SEC_GPA / W01Page != W01_RESET_GPA / W01Page,
               "SEC must be in a separate page of pinned XIP CODE");

static const char *w01_read_fd(EFI_FILE_PROTOCOL *root, CHAR16 *name, UINT8 *dest, UINTN bytes)
{
    EFI_FILE_PROTOCOL *fd;
    if (root->Open(root,&fd,name,EFI_FILE_MODE_READ,0)!=EFI_SUCCESS) return "FLASH OPEN";
    UINTN n=bytes;
    UINT8 extra;
    const char *e=NULL;
    if (fd->Read(fd,&n,dest)!=EFI_SUCCESS || n!=bytes) e="FLASH SHORT";
    else {
        n=1;
        if (fd->Read(fd,&n,&extra)!=EFI_SUCCESS || n!=0) e="FLASH EOF";
    }
    if (fd->Close(fd)!=EFI_SUCCESS && !e) e="FLASH CLOSE";
    return e;
}
static const char *w01_read_media(EFI_HANDLE image, EFI_SYSTEM_TABLE *st, StockArena *arena)
{
    EFI_GUID image_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID, fs_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *loaded;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    EFI_FILE_PROTOCOL *root;
    EFI_BOOT_SERVICES *bs=st->BootServices;
    if (bs->HandleProtocol(image,&image_guid,(void **)&loaded)!=EFI_SUCCESS || !loaded ||
        !loaded->DeviceHandle) return "MEDIA IMAGE";
    if (bs->HandleProtocol(loaded->DeviceHandle,&fs_guid,(void **)&fs)!=EFI_SUCCESS || !fs ||
        fs->OpenVolume(fs,&root)!=EFI_SUCCESS) return "MEDIA VOLUME";
    UINT8 *flash=w01_page(arena,W01Flash);
    const char *e=w01_read_fd(root,L"\\W01CODE.FD",flash+W01VarsBytes,W01CodeBytes);
    if (!e) e=w01_read_fd(root,L"\\W01VARS.FD",flash,W01VarsBytes);
    if (root->Close(root)!=EFI_SUCCESS && !e) e="VOLUME CLOSE";
    return e;
}
static BOOLEAN w01_digest(const UINT8 *p, UINTN n, const UINT8 pin[32])
{
    UINT8 actual[32];
    hv_sha256(p,n,actual);
    for (unsigned i=0;i<32;++i) if (actual[i]!=pin[i]) return FALSE;
    return TRUE;
}
#endif
