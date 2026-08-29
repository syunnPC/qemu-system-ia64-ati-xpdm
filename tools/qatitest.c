/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#define COBJMACROS
#include <ddraw.h>
#include <stdio.h>
#include <stdlib.h>

#include "qati.h"

#define QATI_FILL_ITERATIONS       400
#define QATI_COPY_ITERATIONS       300
#define QATI_TEXT_ITERATIONS       200
#define QATI_DDRAW_ITERATIONS      200

typedef struct _QATI_DDRAW_RESULT {
    BOOL Available;
    BOOL CapsValid;
    BOOL SurfaceCreateOk;
    BOOL FillOk;
    BOOL CopyOk;
    BOOL ReadbackOk;
    BOOL StatusOk;
    HRESULT Status;
    DWORD VideoMemoryTotal;
    DWORD VideoMemoryFree;
    double FillMilliseconds;
    double CopyMilliseconds;
} QATI_DDRAW_RESULT, *PQATI_DDRAW_RESULT;

static double
QatiElapsedMilliseconds(
    LARGE_INTEGER Start,
    LARGE_INTEGER End,
    LARGE_INTEGER Frequency
    )
{
    return ((double)(End.QuadPart - Start.QuadPart) * 1000.0) /
           (double)Frequency.QuadPart;
}

static COLORREF
QatiReadScreenPixel(
    HDC Screen,
    int X,
    int Y
    )
{
    BITMAPINFO bitmapInfo;
    HDC memory;
    HBITMAP bitmap;
    HGDIOBJ oldBitmap;
    PULONG bits;
    ULONG value;
    COLORREF pixel;

    ZeroMemory(&bitmapInfo, sizeof(bitmapInfo));
    bitmapInfo.bmiHeader.biSize = sizeof(bitmapInfo.bmiHeader);
    bitmapInfo.bmiHeader.biWidth = 1;
    bitmapInfo.bmiHeader.biHeight = -1;
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;

    bits = NULL;
    bitmap = CreateDIBSection(
        Screen,
        &bitmapInfo,
        DIB_RGB_COLORS,
        (PVOID *)&bits,
        NULL,
        0);
    if (bitmap == NULL || bits == NULL) {
        return CLR_INVALID;
    }

    memory = CreateCompatibleDC(Screen);
    if (memory == NULL) {
        DeleteObject(bitmap);
        return CLR_INVALID;
    }

    oldBitmap = SelectObject(memory, bitmap);
    pixel = CLR_INVALID;
    if (oldBitmap != NULL &&
        BitBlt(memory, 0, 0, 1, 1, Screen, X, Y, SRCCOPY)) {
        GdiFlush();
        value = *bits;
        pixel = RGB(
            (BYTE)(value >> 16),
            (BYTE)(value >> 8),
            (BYTE)value);
    }
    if (oldBitmap != NULL) {
        SelectObject(memory, oldBitmap);
    }
    DeleteDC(memory);
    DeleteObject(bitmap);
    return pixel;
}

static VOID
QatiRunDirectDrawTest(
    LARGE_INTEGER PerformanceFrequency,
    FILE *Output,
    PQATI_DDRAW_RESULT Result
    )
{
    LPDIRECTDRAW directDraw;
    LPDIRECTDRAWSURFACE source;
    LPDIRECTDRAWSURFACE destination;
    DDSURFACEDESC surfaceDescription;
    DDCAPS hardwareCaps;
    DDCAPS emulationCaps;
    DDBLTFX effects;
    RECT sourceRectangle;
    RECT destinationRectangle;
    LARGE_INTEGER start;
    LARGE_INTEGER end;
    HRESULT status;
    ULONG pixel;
    int i;

    ZeroMemory(Result, sizeof(*Result));
    Result->Status = DDERR_GENERIC;
    directDraw = NULL;
    source = NULL;
    destination = NULL;

    status = DirectDrawCreate(NULL, &directDraw, NULL);
    if (FAILED(status)) {
        Result->Status = status;
        return;
    }
    Result->Available = TRUE;
    status = IDirectDraw_SetCooperativeLevel(
        directDraw, GetDesktopWindow(), DDSCL_NORMAL);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }

    ZeroMemory(&hardwareCaps, sizeof(hardwareCaps));
    ZeroMemory(&emulationCaps, sizeof(emulationCaps));
    hardwareCaps.dwSize = sizeof(hardwareCaps);
    emulationCaps.dwSize = sizeof(emulationCaps);
    status = IDirectDraw_GetCaps(
        directDraw, &hardwareCaps, &emulationCaps);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }
    Result->VideoMemoryTotal = hardwareCaps.dwVidMemTotal;
    Result->VideoMemoryFree = hardwareCaps.dwVidMemFree;
    Result->CapsValid =
        (hardwareCaps.dwCaps & DDCAPS_BLT) != 0 &&
        (hardwareCaps.dwCaps & DDCAPS_BLTCOLORFILL) != 0 &&
        hardwareCaps.dwVidMemTotal != 0 &&
        hardwareCaps.dwVidMemFree != 0;

    ZeroMemory(&surfaceDescription, sizeof(surfaceDescription));
    surfaceDescription.dwSize = sizeof(surfaceDescription);
    surfaceDescription.dwFlags =
        DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    surfaceDescription.ddsCaps.dwCaps =
        DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY;
    surfaceDescription.dwWidth = 256;
    surfaceDescription.dwHeight = 128;
    status = IDirectDraw_CreateSurface(
        directDraw,
        &surfaceDescription,
        &source,
        NULL);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }
    status = IDirectDraw_CreateSurface(
        directDraw,
        &surfaceDescription,
        &destination,
        NULL);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }
    Result->SurfaceCreateOk = TRUE;

    ZeroMemory(&effects, sizeof(effects));
    effects.dwSize = sizeof(effects);
    QueryPerformanceCounter(&start);
    Result->FillOk = TRUE;
    for (i = 0; i < QATI_DDRAW_ITERATIONS; i++) {
        effects.dwFillColor =
            0x00100000 | ((DWORD)i << 8) | (DWORD)i;
        status = IDirectDrawSurface_Blt(
            destination,
            NULL,
            NULL,
            NULL,
            DDBLT_COLORFILL | DDBLT_WAIT,
            &effects);
        if (FAILED(status)) {
            Result->FillOk = FALSE;
            Result->Status = status;
            goto Cleanup;
        }
    }
    QueryPerformanceCounter(&end);
    Result->FillMilliseconds = QatiElapsedMilliseconds(
        start, end, PerformanceFrequency);

    effects.dwFillColor = 0x003579bd;
    status = IDirectDrawSurface_Blt(
        source,
        NULL,
        NULL,
        NULL,
        DDBLT_COLORFILL | DDBLT_WAIT,
        &effects);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }
    sourceRectangle.left = 0;
    sourceRectangle.top = 0;
    sourceRectangle.right = 128;
    sourceRectangle.bottom = 64;
    destinationRectangle.left = 4;
    destinationRectangle.top = 8;
    destinationRectangle.right = 132;
    destinationRectangle.bottom = 72;
    QueryPerformanceCounter(&start);
    Result->CopyOk = TRUE;
    for (i = 0; i < QATI_DDRAW_ITERATIONS; i++) {
        status = IDirectDrawSurface_Blt(
            destination,
            &destinationRectangle,
            source,
            &sourceRectangle,
            DDBLT_WAIT,
            NULL);
        if (FAILED(status)) {
            Result->CopyOk = FALSE;
            Result->Status = status;
            goto Cleanup;
        }
    }
    QueryPerformanceCounter(&end);
    Result->CopyMilliseconds = QatiElapsedMilliseconds(
        start, end, PerformanceFrequency);
    Result->StatusOk = SUCCEEDED(IDirectDrawSurface_GetBltStatus(
        destination, DDGBS_ISBLTDONE));

    ZeroMemory(&surfaceDescription, sizeof(surfaceDescription));
    surfaceDescription.dwSize = sizeof(surfaceDescription);
    status = IDirectDrawSurface_Lock(
        destination,
        NULL,
        &surfaceDescription,
        DDLOCK_READONLY | DDLOCK_WAIT,
        NULL);
    if (FAILED(status)) {
        Result->Status = status;
        goto Cleanup;
    }
    fprintf(Output,
            "directdraw_lock_address=%p\n"
            "directdraw_lock_pitch=%ld\n"
            "directdraw_lock_width=%lu\n"
            "directdraw_lock_height=%lu\n",
            surfaceDescription.lpSurface,
            surfaceDescription.lPitch,
            (unsigned long)surfaceDescription.dwWidth,
            (unsigned long)surfaceDescription.dwHeight);
    if (surfaceDescription.lpSurface == NULL ||
        surfaceDescription.lPitch <= 0 ||
        IsBadReadPtr(
            (PUCHAR)surfaceDescription.lpSurface +
                16 * surfaceDescription.lPitch +
                16 * sizeof(ULONG),
            sizeof(ULONG))) {
        Result->Status = DDERR_GENERIC;
        IDirectDrawSurface_Unlock(destination, NULL);
        goto Cleanup;
    }
    pixel = *(PULONG)((PUCHAR)surfaceDescription.lpSurface +
        16 * surfaceDescription.lPitch + 16 * sizeof(ULONG));
    Result->ReadbackOk = pixel == 0x003579bd;
    IDirectDrawSurface_Unlock(destination, NULL);
    Result->Status = DD_OK;

Cleanup:
    if (destination != NULL) {
        IDirectDrawSurface_Release(destination);
    }
    if (source != NULL) {
        IDirectDrawSurface_Release(source);
    }
    if (directDraw != NULL) {
        IDirectDraw_Release(directDraw);
    }
}

static BOOL
QatiRunCursorTest(
    int Width,
    int Height
    )
{
    static const char className[] = "QatiCursorTestWindow";
    WNDCLASSA windowClass;
    HINSTANCE instance;
    HCURSOR cursor;
    HWND window;
    MSG message;
    BYTE andMask[32 * 4];
    BYTE xorMask[32 * 4];
    int x;
    int y;
    int i;

    FillMemory(andMask, sizeof(andMask), 0xff);
    ZeroMemory(xorMask, sizeof(xorMask));
    for (y = 0; y < 20; y++) {
        for (x = 0; x <= y / 2; x++) {
            andMask[y * 4 + x / 8] &=
                (BYTE)~(0x80 >> (x & 7));
        }
    }

    instance = GetModuleHandle(NULL);
    cursor = CreateCursor(
        instance, 0, 0, 32, 32, andMask, xorMask);
    if (cursor == NULL) {
        return FALSE;
    }

    ZeroMemory(&windowClass, sizeof(windowClass));
    windowClass.lpfnWndProc = DefWindowProcA;
    windowClass.hInstance = instance;
    windowClass.hCursor = cursor;
    windowClass.lpszClassName = className;
    if (!RegisterClassA(&windowClass)) {
        DestroyCursor(cursor);
        return FALSE;
    }

    window = CreateWindowExA(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        className,
        "",
        WS_POPUP | WS_VISIBLE,
        Width / 2 - 32,
        Height / 2 - 32,
        64,
        64,
        NULL,
        NULL,
        instance,
        NULL);
    if (window == NULL) {
        UnregisterClassA(className, instance);
        DestroyCursor(cursor);
        return FALSE;
    }

    SetCursorPos(Width / 2, Height / 2);
    SetCursor(cursor);
    for (i = 0; i < 20; i++) {
        while (PeekMessage(
                   &message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
        Sleep(10);
    }
    SetCursorPos(Width / 2 + 8, Height / 2 + 8);
    for (i = 0; i < 5; i++) {
        while (PeekMessage(
                   &message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
        Sleep(10);
    }

    DestroyWindow(window);
    UnregisterClassA(className, instance);
    DestroyCursor(cursor);
    return TRUE;
}

static BOOL
QatiRunAlphaCursorTest(
    int Width,
    int Height
    )
{
    static const char className[] = "QatiAlphaCursorTestWindow";
    BITMAPINFO bitmapInfo;
    ICONINFO iconInfo;
    WNDCLASSA windowClass;
    HINSTANCE instance;
    HCURSOR cursor;
    HCURSOR previousCursor;
    HBITMAP colorBitmap;
    HBITMAP maskBitmap;
    HWND window;
    MSG message;
    PULONG pixels;
    BYTE maskBits[32 * 4];
    ULONG alpha;
    ULONG red;
    ULONG green;
    ULONG blue;
    int x;
    int y;
    int i;

    ZeroMemory(&bitmapInfo, sizeof(bitmapInfo));
    bitmapInfo.bmiHeader.biSize = sizeof(bitmapInfo.bmiHeader);
    bitmapInfo.bmiHeader.biWidth = 32;
    bitmapInfo.bmiHeader.biHeight = -32;
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;
    pixels = NULL;
    colorBitmap = CreateDIBSection(
        NULL,
        &bitmapInfo,
        DIB_RGB_COLORS,
        (PVOID *)&pixels,
        NULL,
        0);
    ZeroMemory(maskBits, sizeof(maskBits));
    maskBitmap = CreateBitmap(32, 32, 1, 1, maskBits);
    if (colorBitmap == NULL || pixels == NULL || maskBitmap == NULL) {
        if (colorBitmap != NULL) {
            DeleteObject(colorBitmap);
        }
        if (maskBitmap != NULL) {
            DeleteObject(maskBitmap);
        }
        return FALSE;
    }
    ZeroMemory(pixels, 32 * 32 * sizeof(ULONG));

    for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
            if (x <= y / 2 || (x >= 8 && x < 20 && y >= 20 && y < 25)) {
                alpha = x < 8 ? 0xff : 0xa0;
                red = (0xff * alpha + 127) / 255;
                green = (0x80 * alpha + 127) / 255;
                blue = (0x20 * alpha + 127) / 255;
                pixels[y * 32 + x] =
                    (alpha << 24) | (red << 16) | (green << 8) | blue;
            }
        }
    }

    ZeroMemory(&iconInfo, sizeof(iconInfo));
    iconInfo.fIcon = FALSE;
    iconInfo.xHotspot = 0;
    iconInfo.yHotspot = 0;
    iconInfo.hbmMask = maskBitmap;
    iconInfo.hbmColor = colorBitmap;
    cursor = (HCURSOR)CreateIconIndirect(&iconInfo);
    DeleteObject(maskBitmap);
    DeleteObject(colorBitmap);
    if (cursor == NULL) {
        return FALSE;
    }

    instance = GetModuleHandle(NULL);
    ZeroMemory(&windowClass, sizeof(windowClass));
    windowClass.lpfnWndProc = DefWindowProcA;
    windowClass.hInstance = instance;
    windowClass.hCursor = cursor;
    windowClass.lpszClassName = className;
    if (!RegisterClassA(&windowClass)) {
        DestroyCursor(cursor);
        return FALSE;
    }

    window = CreateWindowExA(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        className,
        "",
        WS_POPUP | WS_VISIBLE,
        Width / 2 - 32,
        Height / 2 - 32,
        64,
        64,
        NULL,
        NULL,
        instance,
        NULL);
    if (window == NULL) {
        UnregisterClassA(className, instance);
        DestroyCursor(cursor);
        return FALSE;
    }

    SetCursorPos(Width / 2, Height / 2);
    previousCursor = SetCursor(cursor);
    for (i = 0; i < 20; i++) {
        while (PeekMessage(&message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
        Sleep(10);
    }
    SetCursor(previousCursor);
    DestroyWindow(window);
    UnregisterClassA(className, instance);
    DestroyCursor(cursor);
    return TRUE;
}

static BOOL
QatiHardwareIdentityValid(
    const QATI_STATS *Stats
    )
{
    ULONG atiFeatures;

    atiFeatures = QATI_CAP_RADEON_2D |
                  QATI_CAP_ARGB_CURSOR;
    if (Stats->DeviceId == QATI_DEVICE_ID_RAGE128_PF) {
        return (Stats->Capabilities & atiFeatures) == 0;
    }
    if (Stats->DeviceId == QATI_DEVICE_ID_RADEON_QY) {
        return (Stats->Capabilities & atiFeatures) == atiFeatures;
    }
    if (Stats->DeviceId == QATI_DEVICE_ID_ES1000) {
        return (Stats->Capabilities &
                (QATI_CAP_RADEON_2D | QATI_CAP_ARGB_CURSOR)) ==
                   (QATI_CAP_RADEON_2D | QATI_CAP_ARGB_CURSOR);
    }
    return FALSE;
}

int __cdecl
main(
    int ArgumentCount,
    char **Arguments
    )
{
    const char *outputName;
    FILE *output;
    DEVMODE originalMode;
    DEVMODE requestedMode;
    DEVMODE enumeratedMode;
    DWORD enumeratedModeIndex;
    LONG modeChangeStatus;
    BOOL modeChanged;
    BOOL requestedModeFound;
    HDC screen;
    HDC savedScreen;
    HBITMAP savedBitmap;
    HGDIOBJ oldSavedBitmap;
    HBRUSH brush;
    HGDIOBJ oldBrush;
    LARGE_INTEGER frequency;
    LARGE_INTEGER start;
    LARGE_INTEGER end;
    double fillMilliseconds;
    double copyMilliseconds;
    double textMilliseconds;
    int width;
    int height;
    int bitsPerPixel;
    int requestedFrequency;
    int availableModeCount;
    int i;
    int x;
    int y;
    COLORREF testPixel;
    POINT originalCursor;
    BOOL fillOk;
    BOOL copyOk;
    BOOL textOk;
    BOOL cursorPositionOk;
    BOOL cursorTestOk;
    BOOL alphaCursorExpected;
    BOOL alphaCursorTestOk;
    BOOL activeModeOk;
    BOOL preferredModeOk;
    BOOL hardwareIdentityOk;
    BOOL statsAccelerationOk;
    QATI_STATS statsBefore;
    QATI_STATS statsAfter;
    BOOL statsBeforeOk;
    BOOL statsAfterOk;
    QATI_DDRAW_RESULT directDrawResult;

    outputName = ArgumentCount > 1 ? Arguments[1] : "qatitest.txt";
    output = fopen(outputName, "wt");
    if (output == NULL) {
        return 2;
    }
    setvbuf(output, NULL, _IONBF, 0);

    modeChangeStatus = DISP_CHANGE_SUCCESSFUL;
    modeChanged = FALSE;
    requestedModeFound = ArgumentCount < 4;
    requestedFrequency = ArgumentCount >= 5 ? atoi(Arguments[4]) : 60;
    availableModeCount = 0;
    for (enumeratedModeIndex = 0; ; enumeratedModeIndex++) {
        ZeroMemory(&enumeratedMode, sizeof(enumeratedMode));
        enumeratedMode.dmSize = sizeof(enumeratedMode);
        if (!EnumDisplaySettings(
                NULL, enumeratedModeIndex, &enumeratedMode)) {
            break;
        }
        fprintf(
            output,
            "available_mode_%d=%lux%lux%lu@%lu\n",
            availableModeCount,
            (unsigned long)enumeratedMode.dmPelsWidth,
            (unsigned long)enumeratedMode.dmPelsHeight,
            (unsigned long)enumeratedMode.dmBitsPerPel,
            (unsigned long)enumeratedMode.dmDisplayFrequency);
        if (ArgumentCount >= 4 &&
            enumeratedMode.dmPelsWidth == (DWORD)atoi(Arguments[2]) &&
            enumeratedMode.dmPelsHeight == (DWORD)atoi(Arguments[3]) &&
            enumeratedMode.dmBitsPerPel == 32 &&
            enumeratedMode.dmDisplayFrequency ==
                (DWORD)requestedFrequency) {
            requestedModeFound = TRUE;
        }
        availableModeCount++;
    }
    fprintf(output, "available_mode_count=%d\n", availableModeCount);
    fprintf(output, "requested_mode_found=%d\n", requestedModeFound);

    ZeroMemory(&originalMode, sizeof(originalMode));
    originalMode.dmSize = sizeof(originalMode);
    if (ArgumentCount >= 4 &&
        EnumDisplaySettings(
            NULL, ENUM_CURRENT_SETTINGS, &originalMode)) {
        ZeroMemory(&requestedMode, sizeof(requestedMode));
        requestedMode.dmSize = sizeof(requestedMode);
        requestedMode.dmPelsWidth = (DWORD)atoi(Arguments[2]);
        requestedMode.dmPelsHeight = (DWORD)atoi(Arguments[3]);
        requestedMode.dmBitsPerPel = 32;
        requestedMode.dmDisplayFrequency = (DWORD)requestedFrequency;
        requestedMode.dmFields =
            DM_PELSWIDTH |
            DM_PELSHEIGHT |
            DM_BITSPERPEL |
            DM_DISPLAYFREQUENCY;
        modeChangeStatus = ChangeDisplaySettings(
            &requestedMode, CDS_FULLSCREEN);
        modeChanged = modeChangeStatus == DISP_CHANGE_SUCCESSFUL;
        if (!modeChanged) {
            fprintf(output, "ERROR ChangeDisplaySettings %ld\n",
                    modeChangeStatus);
            fclose(output);
            return 4;
        }
        Sleep(1000);
    }

    screen = GetDC(NULL);
    if (screen == NULL) {
        fprintf(output, "ERROR GetDC\n");
        if (modeChanged) {
            ChangeDisplaySettings(&originalMode, CDS_FULLSCREEN);
        }
        fclose(output);
        return 3;
    }

    width = GetSystemMetrics(SM_CXSCREEN);
    height = GetSystemMetrics(SM_CYSCREEN);
    bitsPerPixel =
        GetDeviceCaps(screen, BITSPIXEL) * GetDeviceCaps(screen, PLANES);
    QueryPerformanceFrequency(&frequency);
    cursorPositionOk = GetCursorPos(&originalCursor);

    savedScreen = CreateCompatibleDC(screen);
    savedBitmap = NULL;
    oldSavedBitmap = NULL;
    if (savedScreen != NULL) {
        savedBitmap = CreateCompatibleBitmap(screen, width, height);
        if (savedBitmap != NULL) {
            oldSavedBitmap = SelectObject(savedScreen, savedBitmap);
            if (oldSavedBitmap == NULL ||
                !BitBlt(savedScreen, 0, 0, width, height,
                        screen, 0, 0, SRCCOPY)) {
                if (oldSavedBitmap != NULL) {
                    SelectObject(savedScreen, oldSavedBitmap);
                    oldSavedBitmap = NULL;
                }
                DeleteObject(savedBitmap);
                savedBitmap = NULL;
            }
        }
    }

    ZeroMemory(&statsBefore, sizeof(statsBefore));
    ZeroMemory(&statsAfter, sizeof(statsAfter));
    statsBeforeOk = ExtEscape(
        screen,
        QATI_ESCAPE_QUERY_STATS,
        0,
        NULL,
        sizeof(statsBefore),
        (LPSTR)&statsBefore) == sizeof(statsBefore);

    brush = CreateSolidBrush(RGB(0x24, 0x68, 0xac));
    oldBrush = SelectObject(screen, brush);
    PatBlt(screen, 0, 0, 1, 1, PATCOPY);
    GdiFlush();

    QueryPerformanceCounter(&start);
    fillOk = TRUE;
    for (i = 0; i < QATI_FILL_ITERATIONS; i++) {
        x = (i * 37) % (width > 96 ? width - 96 : 1);
        y = (i * 23) % (height > 64 ? height - 64 : 1);
        if (!PatBlt(screen, x, y, 96, 64, PATCOPY)) {
            fillOk = FALSE;
            break;
        }
    }
    GdiFlush();
    QueryPerformanceCounter(&end);
    fillMilliseconds =
        QatiElapsedMilliseconds(start, end, frequency);

    QueryPerformanceCounter(&start);
    copyOk = TRUE;
    for (i = 0; i < QATI_COPY_ITERATIONS; i++) {
        x = (i * 29) % (width > 160 ? width - 160 : 1);
        y = (i * 17) % (height > 96 ? height - 96 : 1);
        if (!BitBlt(screen, x + 8, y + 8, 128, 72,
                    screen, x, y, SRCCOPY)) {
            copyOk = FALSE;
            break;
        }
    }
    GdiFlush();
    QueryPerformanceCounter(&end);
    copyMilliseconds =
        QatiElapsedMilliseconds(start, end, frequency);

    SetTextColor(screen, RGB(0xff, 0xff, 0xff));
    SetBkColor(screen, RGB(0x20, 0x20, 0x20));
    QueryPerformanceCounter(&start);
    textOk = TRUE;
    for (i = 0; i < QATI_TEXT_ITERATIONS; i++) {
        x = (i * 31) % (width > 220 ? width - 220 : 1);
        y = (i * 19) % (height > 20 ? height - 20 : 1);
        if (!TextOutA(screen, x, y, "QEMU ATI XPDM", 13)) {
            textOk = FALSE;
            break;
        }
    }
    GdiFlush();
    QueryPerformanceCounter(&end);
    textMilliseconds =
        QatiElapsedMilliseconds(start, end, frequency);

    SelectObject(screen, oldBrush);
    DeleteObject(brush);

    brush = CreateSolidBrush(RGB(0x24, 0x68, 0xac));
    oldBrush = SelectObject(screen, brush);
    PatBlt(screen, 0, 0, 32, 32, PATCOPY);
    GdiFlush();
    testPixel = QatiReadScreenPixel(screen, 8, 8);
    SelectObject(screen, oldBrush);
    DeleteObject(brush);

    QatiRunDirectDrawTest(frequency, output, &directDrawResult);
    cursorTestOk = QatiRunCursorTest(width, height);
    alphaCursorExpected = statsBeforeOk &&
        (statsBefore.Capabilities & QATI_CAP_ARGB_CURSOR) != 0;
    alphaCursorTestOk = !alphaCursorExpected ||
        QatiRunAlphaCursorTest(width, height);

    statsAfterOk = ExtEscape(
        screen,
        QATI_ESCAPE_QUERY_STATS,
        0,
        NULL,
        sizeof(statsAfter),
        (LPSTR)&statsAfter) == sizeof(statsAfter);
    activeModeOk = ArgumentCount < 4 ||
        (width == atoi(Arguments[2]) &&
         height == atoi(Arguments[3]));
    preferredModeOk = statsAfterOk && statsAfter.EdidValid &&
        (ArgumentCount < 4 ||
         (statsAfter.PreferredWidth == (ULONG)atoi(Arguments[2]) &&
          statsAfter.PreferredHeight == (ULONG)atoi(Arguments[3]) &&
          statsAfter.PreferredFrequency == (ULONG)requestedFrequency));
    hardwareIdentityOk = statsAfterOk &&
        QatiHardwareIdentityValid(&statsAfter);
    statsAccelerationOk = statsBeforeOk && statsAfterOk &&
        statsAfter.Version == QATI_STATS_VERSION &&
        statsAfter.FillCommands > statsBefore.FillCommands &&
        statsAfter.CopyCommands > statsBefore.CopyCommands &&
        statsAfter.CursorShapes > statsBefore.CursorShapes &&
        statsAfter.CursorMoves > statsBefore.CursorMoves;
    if (cursorPositionOk) {
        SetCursorPos(originalCursor.x, originalCursor.y);
    }

    fprintf(output, "width=%d\n", width);
    fprintf(output, "height=%d\n", height);
    fprintf(output, "bits_per_pixel=%d\n", bitsPerPixel);
    fprintf(output, "active_mode_ok=%d\n", activeModeOk);
    fprintf(output, "mode_change_status=%ld\n", modeChangeStatus);
    fprintf(output, "fill_iterations=%d\n", QATI_FILL_ITERATIONS);
    fprintf(output, "fill_ms=%.3f\n", fillMilliseconds);
    fprintf(output, "fill_ok=%d\n", fillOk);
    fprintf(output, "copy_iterations=%d\n", QATI_COPY_ITERATIONS);
    fprintf(output, "copy_ms=%.3f\n", copyMilliseconds);
    fprintf(output, "copy_ok=%d\n", copyOk);
    fprintf(output, "text_iterations=%d\n", QATI_TEXT_ITERATIONS);
    fprintf(output, "text_ms=%.3f\n", textMilliseconds);
    fprintf(output, "text_ok=%d\n", textOk);
    fprintf(output, "test_pixel=%06lx\n",
            (unsigned long)(testPixel & 0x00ffffff));
    fprintf(output, "cursor_test_ok=%d\n", cursorTestOk);
    fprintf(output, "alpha_cursor_expected=%d\n", alphaCursorExpected);
    fprintf(output, "alpha_cursor_test_ok=%d\n", alphaCursorTestOk);
    fprintf(output, "directdraw_available=%d\n",
            directDrawResult.Available);
    fprintf(output, "directdraw_caps_valid=%d\n",
            directDrawResult.CapsValid);
    fprintf(output, "directdraw_surface_create_ok=%d\n",
            directDrawResult.SurfaceCreateOk);
    fprintf(output, "directdraw_fill_iterations=%d\n",
            QATI_DDRAW_ITERATIONS);
    fprintf(output, "directdraw_fill_ms=%.3f\n",
            directDrawResult.FillMilliseconds);
    fprintf(output, "directdraw_fill_ok=%d\n",
            directDrawResult.FillOk);
    fprintf(output, "directdraw_copy_iterations=%d\n",
            QATI_DDRAW_ITERATIONS);
    fprintf(output, "directdraw_copy_ms=%.3f\n",
            directDrawResult.CopyMilliseconds);
    fprintf(output, "directdraw_copy_ok=%d\n",
            directDrawResult.CopyOk);
    fprintf(output, "directdraw_readback_ok=%d\n",
            directDrawResult.ReadbackOk);
    fprintf(output, "directdraw_status_ok=%d\n",
            directDrawResult.StatusOk);
    fprintf(output, "directdraw_status=%08lx\n",
            (unsigned long)directDrawResult.Status);
    fprintf(output, "directdraw_video_memory_total=%lu\n",
            (unsigned long)directDrawResult.VideoMemoryTotal);
    fprintf(output, "directdraw_video_memory_free=%lu\n",
            (unsigned long)directDrawResult.VideoMemoryFree);
    fprintf(output, "stats_before_ok=%d\n", statsBeforeOk);
    fprintf(output, "stats_after_ok=%d\n", statsAfterOk);
    fprintf(output, "preferred_mode_ok=%d\n", preferredModeOk);
    fprintf(output, "hardware_identity_ok=%d\n", hardwareIdentityOk);
    fprintf(output, "stats_acceleration_ok=%d\n",
            statsAccelerationOk);
    if (statsBeforeOk && statsAfterOk) {
        fprintf(output, "stats_version=%lu\n",
                statsAfter.Version);
        fprintf(output, "device_id=%04lx\n",
                statsAfter.DeviceId);
        fprintf(output, "capabilities=%08lx\n",
                statsAfter.Capabilities);
        fprintf(output, "edid_valid=%lu\n",
                statsAfter.EdidValid);
        fprintf(output, "driver_mode_count=%lu\n",
                statsAfter.ModeCount);
        fprintf(output, "preferred_mode=%lux%lu@%lu\n",
                statsAfter.PreferredWidth,
                statsAfter.PreferredHeight,
                statsAfter.PreferredFrequency);
        fprintf(output, "mode_sets_delta=%lu\n",
                statsAfter.ModeSets - statsBefore.ModeSets);
        fprintf(output, "fill_commands_delta=%lu\n",
                statsAfter.FillCommands - statsBefore.FillCommands);
        fprintf(output, "copy_commands_delta=%lu\n",
                statsAfter.CopyCommands - statsBefore.CopyCommands);
        fprintf(output, "cursor_shapes_delta=%lu\n",
                statsAfter.CursorShapes - statsBefore.CursorShapes);
        fprintf(output, "cursor_moves_delta=%lu\n",
                statsAfter.CursorMoves - statsBefore.CursorMoves);
        fprintf(output, "software_fallbacks_delta=%lu\n",
                statsAfter.SoftwareFallbacks -
                statsBefore.SoftwareFallbacks);
    }

    if (savedBitmap != NULL) {
        BitBlt(screen, 0, 0, width, height,
               savedScreen, 0, 0, SRCCOPY);
        GdiFlush();
        SelectObject(savedScreen, oldSavedBitmap);
        DeleteObject(savedBitmap);
    }
    if (savedScreen != NULL) {
        DeleteDC(savedScreen);
    }

    ReleaseDC(NULL, screen);
    if (modeChanged) {
        ChangeDisplaySettings(&originalMode, CDS_FULLSCREEN);
    }
    fclose(output);
    return requestedModeFound && activeModeOk &&
           fillOk && copyOk && textOk && cursorTestOk &&
           alphaCursorTestOk && hardwareIdentityOk &&
           directDrawResult.Available &&
           directDrawResult.CapsValid &&
           directDrawResult.SurfaceCreateOk &&
           directDrawResult.FillOk &&
           directDrawResult.CopyOk &&
           directDrawResult.ReadbackOk &&
           directDrawResult.StatusOk &&
           preferredModeOk && statsAccelerationOk &&
           bitsPerPixel == 32 &&
           testPixel == RGB(0x24, 0x68, 0xac) ? 0 : 1;
}
