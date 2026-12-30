# SPDX-License-Identifier: MIT
"""Stage the M261DB high-memory region into the private Mu Host package."""
from stock import need


def apply(package):
    high_base = 0x980000000
    high_size = 0x180000000
    high_end = high_base + high_size
    sec_p = package / 'Sec/VeniceSec.c'
    sec = sec_p.read_text()
    for old, new, msg in [
        ('  UINTN Covered = 0;\n',
         '  UINTN Covered = 0, HighCovered = 0;\n',
         'VeniceSec Covered decl'),
        ('    if (A <= VENICE_IMAGE_BASE && A + B >= VENICE_IMAGE_END) { ++Covered; }\n'
         '  }\n'
         '  return Covered == 1;',
         f'    if (A <= VENICE_IMAGE_BASE && A + B >= VENICE_IMAGE_END) {{ ++Covered; }}\n'
         f'    if (A <= {hex(high_base)}ULL && A + B >= {hex(high_end)}ULL) {{ ++HighCovered; }}\n'
         '  }\n'
         '  return Covered == 1 && HighCovered == 1;',
         'VeniceSec HighCovered'),
        ('        if (!Size || Conflict (Start, Size, VENICE_IMAGE_BASE, VENICE_IMAGE_END)) { return FALSE; }',
         '        if (!Size || Conflict (Start, Size, VENICE_IMAGE_BASE, VENICE_IMAGE_END) ||\n'
         f'            Conflict (Start, Size, {hex(high_base)}ULL, {hex(high_end)}ULL)) {{ return FALSE; }}',
         'VeniceSec Reservations'),
    ]:
        need(sec.count(old) == 1, msg)
        sec = sec.replace(old, new, 1)
    sec_p.write_text(sec)

    inf_p = package / 'Dispatch/HakiHostDxe.inf'
    inf = inf_p.read_text()
    old_inf = '  HobLib\n  UefiDriverEntryPoint'
    new_inf = '  HobLib\n  DxeServicesTableLib\n  UefiDriverEntryPoint'
    need(inf.count(old_inf) == 1, 'HakiHostDxe.inf DxeServicesTableLib anchor')
    inf_p.write_text(inf.replace(old_inf, new_inf, 1))

    dxe_p = package / 'Dispatch/HakiHostDxe.c'
    dxe = dxe_p.read_text()
    for old, new, msg in [
        ('#include <Library/HobLib.h>',
         '#include <Library/HobLib.h>\n#include <Library/DxeServicesTableLib.h>',
         'HakiHostDxe include DxeServicesTableLib'),
        ('STATIC BOOLEAN\nValidMap (CONST VENICE_RECEIPT *R)\n{\n  UINTN Count = 0, Window = 0, Gap = 0, Fv = 0;',
         'STATIC BOOLEAN\nValidMap (CONST VENICE_RECEIPT *R, BOOLEAN ExpectHigh)\n{\n  UINTN Count = 0, Window = 0, Gap = 0, Fv = 0, HighWin = 0;',
         'HakiHostDxe ValidMap decl'),
        ('    CONST EFI_MEMORY_DESCRIPTOR *D = (CONST EFI_MEMORY_DESCRIPTOR *)(R->Map + I);\n'
         '    if (D->PhysicalStart != PriorEnd',
         '    CONST EFI_MEMORY_DESCRIPTOR *D = (CONST EFI_MEMORY_DESCRIPTOR *)(R->Map + I);\n'
         f'    if (PriorEnd == TOP && D->PhysicalStart == {hex(high_base)}ULL &&\n'
         f'        D->NumberOfPages == ({hex(high_size)}ULL / EFI_PAGE_SIZE) &&\n'
         '        D->Type == EfiConventionalMemory && D->Attribute == EFI_MEMORY_WB &&\n'
         '        D->VirtualStart == 0) {\n'
         '      ++HighWin;\n'
         '      continue;\n'
         '    }\n'
         '    if (D->PhysicalStart != PriorEnd',
         'HakiHostDxe HighWin loop'),
        ('  return Fv == 1 && Gap == 1 && Window == 1 && Count == 1 && PriorEnd == TOP;',
         '  return Fv == 1 && Gap == 1 && Window == 1 && Count == 1 && HighWin == (ExpectHigh ? 1U : 0U) && PriorEnd == TOP;',
         'HakiHostDxe ValidMap ret'),
        ('  if (!ValidMap (R) || CompareMem (APP, "MZ", 2)) {',
         '  if (!ValidMap (R, FALSE) || CompareMem (APP, "MZ", 2)) {',
         'HakiHostDxe ValidMap initial call'),
        ('  Status = Bs->InstallConfigurationTable (&mProgressId, &mProgress);\n'
         '  if (EFI_ERROR (Status)) { goto Done; }\n'
         '  R->Stage = 4;',
         '  Status = Bs->InstallConfigurationTable (&mProgressId, &mProgress);\n'
         '  if (EFI_ERROR (Status)) { goto Done; }\n'
         '  if (!gDS || !gDS->AddMemorySpace) {\n'
         '    Bs->InstallConfigurationTable (&mProgressId, NULL);\n'
         '    Status = EFI_UNSUPPORTED;\n'
         '    goto Done;\n'
         '  }\n'
         '  Status = gDS->AddMemorySpace (\n'
         '    EfiGcdMemoryTypeSystemMemory,\n'
         f'    {hex(high_base)}ULL,\n'
         f'    {hex(high_size)}ULL,\n'
         '    EFI_MEMORY_WB\n'
         '  );\n'
         '  if (EFI_ERROR (Status)) {\n'
         '    Bs->InstallConfigurationTable (&mProgressId, NULL);\n'
         '    goto Done;\n'
         '  }\n'
         '  ZeroMem (R->Map, MAP_CAPACITY);\n'
         '  Bytes = MAP_CAPACITY;\n'
         '  Status = R->MapStatus = Bs->GetMemoryMap (&Bytes, (EFI_MEMORY_DESCRIPTOR *)R->Map,\n'
         '                                            &Key, &Stride, &Version);\n'
         '  R->MapBytes = Bytes;\n'
         '  R->MapKey = Key;\n'
         '  R->DescriptorSize = Stride;\n'
         '  R->DescriptorVersion = Version;\n'
         '  if (EFI_ERROR (Status) || !ValidMap (R, TRUE)) {\n'
         '    Bs->InstallConfigurationTable (&mProgressId, NULL);\n'
         '    Status = EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;\n'
         '    goto Done;\n'
         '  }\n'
         '  R->Stage = 4;',
         'HakiHostDxe AddMemorySpace after LoadImage'),
    ]:
        need(dxe.count(old) == 1, msg)
        dxe = dxe.replace(old, new, 1)
    dxe_p.write_text(dxe)
