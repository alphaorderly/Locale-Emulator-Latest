#pragma once
// Native NLS table ABI required by the pinned core; absent from the public SDK.
// Matches the field layout consumed by RtlInitNlsTables/RtlInitCodePageTable.
#ifndef _NTNLS_
#define _NTNLS_
#define MAXIMUM_LEADBYTES 12
typedef struct _CPTABLEINFO {
    USHORT CodePage, MaximumCharacterSize, DefaultChar, UniDefaultChar;
    USHORT TransDefaultChar, TransUniDefaultChar, DBCSCodePage;
    UCHAR LeadByte[MAXIMUM_LEADBYTES];
    PUSHORT MultiByteTable;
    PVOID WideCharTable;
    PUSHORT DBCSRanges;
    PUSHORT DBCSOffsets;
} CPTABLEINFO, *PCPTABLEINFO;
typedef struct _NLSTABLEINFO {
    CPTABLEINFO OemTableInfo, AnsiTableInfo;
    PUSHORT UpperCaseTable, LowerCaseTable;
} NLSTABLEINFO, *PNLSTABLEINFO;
#endif
