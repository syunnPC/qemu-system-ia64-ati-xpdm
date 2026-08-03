/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#include <newdev.h>
#include <wincrypt.h>
#include <stdio.h>

static void
QatiPrintError(
    const char *Operation,
    DWORD Error
    )
{
    char message[512];
    DWORD count;

    count = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM |
                           FORMAT_MESSAGE_IGNORE_INSERTS,
                           NULL,
                           Error,
                           0,
                           message,
                           sizeof(message),
                           NULL);
    if (count == 0) {
        message[0] = '\0';
    }

    fprintf(stderr,
            "%s failed: error=%lu (0x%08lx) %s\n",
            Operation,
            (unsigned long)Error,
            (unsigned long)Error,
            message);
}

static int
QatiReadFile(
    const char *Path,
    BYTE **Data,
    DWORD *DataSize
    )
{
    HANDLE file;
    DWORD size;
    DWORD bytesRead;
    BYTE *buffer;

    file = CreateFileA(Path,
                       GENERIC_READ,
                       FILE_SHARE_READ,
                       NULL,
                       OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    if (file == INVALID_HANDLE_VALUE) {
        QatiPrintError("CreateFile", GetLastError());
        return 0;
    }

    size = GetFileSize(file, NULL);
    if (size == INVALID_FILE_SIZE || size == 0) {
        QatiPrintError("GetFileSize", GetLastError());
        CloseHandle(file);
        return 0;
    }

    buffer = (BYTE *)HeapAlloc(GetProcessHeap(), 0, size);
    if (buffer == NULL) {
        fprintf(stderr, "HeapAlloc failed\n");
        CloseHandle(file);
        return 0;
    }

    if (!ReadFile(file, buffer, size, &bytesRead, NULL) ||
        bytesRead != size) {
        QatiPrintError("ReadFile", GetLastError());
        HeapFree(GetProcessHeap(), 0, buffer);
        CloseHandle(file);
        return 0;
    }

    CloseHandle(file);
    *Data = buffer;
    *DataSize = size;
    return 1;
}

static int
QatiAddCertificateToStore(
    const char *StoreName,
    const BYTE *Certificate,
    DWORD CertificateSize
    )
{
    HCERTSTORE store;
    BOOL result;

    store = CertOpenStore(CERT_STORE_PROV_SYSTEM_A,
                          0,
                          0,
                          CERT_SYSTEM_STORE_LOCAL_MACHINE,
                          StoreName);
    if (store == NULL) {
        QatiPrintError("CertOpenStore", GetLastError());
        return 0;
    }

    result = CertAddEncodedCertificateToStore(
                 store,
                 X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                 Certificate,
                 CertificateSize,
                 CERT_STORE_ADD_REPLACE_EXISTING,
                 NULL);
    if (!result) {
        QatiPrintError("CertAddEncodedCertificateToStore", GetLastError());
        CertCloseStore(store, 0);
        return 0;
    }

    CertCloseStore(store, 0);
    printf("Certificate added to LocalMachine\\%s\n", StoreName);
    return 1;
}

static int
QatiInstallCertificate(
    const char *CertificatePath
    )
{
    BYTE *certificate;
    DWORD certificateSize;
    int result;

    if (!QatiReadFile(CertificatePath, &certificate, &certificateSize)) {
        return 1;
    }

    result =
        QatiAddCertificateToStore("ROOT",
                                  certificate,
                                  certificateSize) &&
        QatiAddCertificateToStore("TrustedPublisher",
                                  certificate,
                                  certificateSize);

    HeapFree(GetProcessHeap(), 0, certificate);
    return result ? 0 : 1;
}

static int
QatiInstallDriver(
    const char *InfName,
    const char *HardwareId
    )
{
    char fullPath[MAX_PATH];
    DWORD length;
    BOOL rebootRequired;

    length = GetFullPathNameA(InfName,
                              sizeof(fullPath),
                              fullPath,
                              NULL);
    if (length == 0 || length >= sizeof(fullPath)) {
        QatiPrintError("GetFullPathName", GetLastError());
        return 1;
    }

    rebootRequired = FALSE;
    printf("Installing %s for %s\n", fullPath, HardwareId);
    if (!UpdateDriverForPlugAndPlayDevicesA(
             NULL,
             HardwareId,
             fullPath,
             INSTALLFLAG_FORCE,
             &rebootRequired)) {
        QatiPrintError("UpdateDriverForPlugAndPlayDevices", GetLastError());
        return 1;
    }

    printf("Driver installed; reboot_required=%u\n",
           rebootRequired ? 1U : 0U);
    return 0;
}

int __cdecl
main(
    int ArgumentCount,
    char **Arguments
    )
{
    if (ArgumentCount == 3 &&
        lstrcmpiA(Arguments[1], "cert") == 0) {
        return QatiInstallCertificate(Arguments[2]);
    }

    if (ArgumentCount == 4 &&
        lstrcmpiA(Arguments[1], "install") == 0) {
        return QatiInstallDriver(Arguments[2], Arguments[3]);
    }

    fprintf(stderr,
            "Usage:\n"
            "  qatiinst cert certificate.cer\n"
            "  qatiinst install driver.inf hardware-id\n");
    return 64;
}
