// W03 has no disk controller. Only this guest-private, immutable source
// buffer is an image input. The allocator sees [32 MiB,128 MiB), not the file.
typedef struct {
  UINT32 Magic;
  UINT32 Length;
} W03_FILE_DESCRIPTOR;

typedef struct {
  EFI_HANDLE                Child;
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
#ifdef W04_BUFFER_SOURCE_PATH
  EFI_HANDLE                Source;
#endif
} W03_HANDOFF;

#ifdef W04_BUFFER_SOURCE_PATH
// The region is outside the board's allocator. No disk, filename, or
// filesystem exists. The protocol interface outlives the child image.
STATIC struct {
  MEMMAP_DEVICE_PATH       Memory;
  EFI_DEVICE_PATH_PROTOCOL End;
} mW04SourcePath = {
  { { HARDWARE_DEVICE_PATH, HW_MEMMAP_DP, { sizeof (MEMMAP_DEVICE_PATH), 0 } },
    EfiReservedMemoryType, SIZE_16MB, 0 },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};
STATIC_ASSERT (sizeof (mW04SourcePath) == 24 + 4, "packed MemMap/End path");
#endif

STATIC BOOLEAN
W03PrepareBootManager (CONST W03_FILE_DESCRIPTOR *Descriptor, W03_HANDOFF *Handoff)
{
  EFI_BOOT_SERVICES *Boot = gDxeCoreST->BootServices;
  EFI_DEVICE_PATH_PROTOCOL *Path = NULL;
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  EFI_STATUS Status;
  UINTN Size = Descriptor->Length;
#ifdef W04_BUFFER_SOURCE_PATH
  VOID *Interface = NULL;
#endif
  if ((Descriptor->Magic != 0x33424d57U) || (Size == 0) || (Size > SIZE_16MB)) {
    return FALSE;
  }

#ifdef W04_BUFFER_SOURCE_PATH
  // Validated 1..16 MiB above, hence the inclusive end is below 32 MiB.
  mW04SourcePath.Memory.EndingAddress = SIZE_16MB + Size - 1;
  Path = &mW04SourcePath.Memory.Header;
  Status = Boot->InstallProtocolInterface (&Handoff->Source, &gEfiDevicePathProtocolGuid,
                   EFI_NATIVE_INTERFACE, Path);
  if ((Status != EFI_SUCCESS) || (Handoff->Source == NULL)) {
    return FALSE;
  }
#endif
  // Pinned CoreLoadImageCommon resolves Path even with a non-NULL buffer.
  // Matching the entire MemMap node leaves the single End node as FilePath.
  Status = Boot->LoadImage (FALSE, gDxeCoreImageHandle, Path,
                  (VOID *)(UINTN)SIZE_16MB, Size, &Handoff->Child);
  if ((Status != EFI_SUCCESS) || (Handoff->Child == NULL)) {
    return FALSE;
  }
  Status = Boot->HandleProtocol (Handoff->Child, &gEfiLoadedImageProtocolGuid, (VOID **)&Handoff->Loaded);
  Loaded = Handoff->Loaded;
  if ((Status != EFI_SUCCESS) || (Loaded == NULL) ||
      (Loaded->ParentHandle != gDxeCoreImageHandle) || (Loaded->SystemTable != gDxeCoreST) ||
      (Loaded->ImageBase == NULL) || (Loaded->ImageSize == 0)) {
    return FALSE;
  }
#ifdef W04_BUFFER_SOURCE_PATH
  if (Loaded->DeviceHandle != Handoff->Source) {
    return FALSE;
  }
  Status = Boot->HandleProtocol (Loaded->DeviceHandle, &gEfiDevicePathProtocolGuid, &Interface);
  if ((Status != EFI_SUCCESS) || (Interface != Path)) {
    return FALSE;
  }
#endif
  return TRUE;
}

#ifndef W04_BUFFER_SOURCE_HOST_TEST
STATIC VOID
W03StartBootManager (VOID)
{
  W03_HANDOFF Handoff = { 0 };
  if (!W03PrepareBootManager ((CONST VOID *)(UINTN)0x00fff000, &Handoff)) {
    return;
  }

  // These registers describe the actual guest service result at the measured
  // OUT. No register supplies an entry address; only CoreStartImage knows it.
  {
    register VOID *Base __asm__ ("r8") = Handoff.Loaded->ImageBase;
    register EFI_HANDLE Handle __asm__ ("r9") = Handoff.Child;
    register EFI_SYSTEM_TABLE *SystemTable __asm__ ("r11") = Handoff.Loaded->SystemTable;
#ifdef W04_BUFFER_SOURCE_PATH
    register EFI_HANDLE Source __asm__ ("r12") = Handoff.Source;
    register EFI_DEVICE_PATH_PROTOCOL *Path __asm__ ("r13") = &mW04SourcePath.Memory.Header;
#endif
    __asm__ __volatile__ ("movl $0x33594452, %%r10d; outl %%eax, %%dx"
      : : "a" ((UINT32)0x33594452), "d" ((UINT16)0x505),
          "r" (Base), "r" (Handle), "r" (SystemTable)
#ifdef W04_BUFFER_SOURCE_PATH
          , "r" (Source), "r" (Path)
#endif
      : "r10", "memory");
  }
  gDxeCoreST->BootServices->StartImage (Handoff.Child, NULL, NULL);
}
#endif
