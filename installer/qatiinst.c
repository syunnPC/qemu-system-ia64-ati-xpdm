/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#include <newdev.h>
#include <setupapi.h>
#include <wincrypt.h>
#include <stdio.h>

static const char *g_QatiHardwareIds[] = {
    "PCI\\VEN_1002&DEV_5046",
    "PCI\\VEN_1002&DEV_5159",
    "PCI\\VEN_1002&DEV_515E"
};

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
        DWORD error;

        error = size == 0 ? ERROR_INVALID_DATA : GetLastError();
        QatiPrintError("GetFileSize", error);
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

static DWORD
QatiInstallDriver(
    const char *InfName,
    const char *HardwareId,
    BOOL ReportFailure
    )
{
    char fullPath[MAX_PATH];
    DWORD error;
    DWORD length;
    BOOL rebootRequired;

    length = GetFullPathNameA(InfName,
                              sizeof(fullPath),
                              fullPath,
                              NULL);
    if (length == 0 || length >= sizeof(fullPath)) {
        error = GetLastError();
        if (error == ERROR_SUCCESS) {
            error = ERROR_INVALID_NAME;
        }
        if (ReportFailure) {
            QatiPrintError("GetFullPathName", error);
        }
        return error;
    }

    rebootRequired = FALSE;
    printf("Installing %s for %s\n", fullPath, HardwareId);
    if (!UpdateDriverForPlugAndPlayDevicesA(
             NULL,
             HardwareId,
             fullPath,
             INSTALLFLAG_FORCE,
             &rebootRequired)) {
        error = GetLastError();
        if (ReportFailure) {
            QatiPrintError("UpdateDriverForPlugAndPlayDevices", error);
        }
        return error;
    }

    printf("Driver installed; reboot_required=%u\n",
           rebootRequired ? 1U : 0U);
    return ERROR_SUCCESS;
}

static int
QatiInstallAnyDriver(
    const char *InfName
    )
{
    DWORD error;
    DWORD firstError;
    ULONG index;

    firstError = ERROR_SUCCESS;
    for (index = 0;
         index < sizeof(g_QatiHardwareIds) / sizeof(g_QatiHardwareIds[0]);
         index++) {
        error = QatiInstallDriver(
            InfName,
            g_QatiHardwareIds[index],
            FALSE);
        if (error == ERROR_SUCCESS) {
            return 0;
        }
        if (error != ERROR_NO_SUCH_DEVINST &&
            firstError == ERROR_SUCCESS) {
            firstError = error;
        }
    }

    error = firstError == ERROR_SUCCESS ?
        ERROR_NO_SUCH_DEVINST : firstError;
    QatiPrintError("Install ATI VGA driver", error);
    return 1;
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
        return QatiInstallDriver(
            Arguments[2], Arguments[3], TRUE) == ERROR_SUCCESS ? 0 : 1;
    }

    if (ArgumentCount == 3 &&
        lstrcmpiA(Arguments[1], "install-any") == 0) {
        return QatiInstallAnyDriver(Arguments[2]);
    }

    fprintf(stderr,
            "Usage:\n"
            "  qatiinst cert certificate.cer\n"
            "  qatiinst install driver.inf hardware-id\n"
            "  qatiinst install-any driver.inf\n");
    return 64;
}
