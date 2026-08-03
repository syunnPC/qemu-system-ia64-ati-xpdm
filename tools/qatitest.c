/*
 * Copyright (C) 2026 syunnPC
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#include "qati.h"

#define QATI_FILL_ITERATIONS       400
#define QATI_COPY_ITERATIONS       300
#define QATI_TEXT_ITERATIONS       200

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
    LONG modeChangeStatus;
    BOOL modeChanged;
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
    QATI_STATS statsBefore;
    QATI_STATS statsAfter;
    BOOL statsBeforeOk;
    BOOL statsAfterOk;

    outputName = ArgumentCount > 1 ? Arguments[1] : "qatitest.txt";
    output = fopen(outputName, "wt");
    if (output == NULL) {
        return 2;
    }

    modeChangeStatus = DISP_CHANGE_SUCCESSFUL;
    modeChanged = FALSE;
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
        requestedMode.dmDisplayFrequency = 60;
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

    cursorTestOk = QatiRunCursorTest(width, height);

    statsAfterOk = ExtEscape(
        screen,
        QATI_ESCAPE_QUERY_STATS,
        0,
        NULL,
        sizeof(statsAfter),
        (LPSTR)&statsAfter) == sizeof(statsAfter);
    if (cursorPositionOk) {
        SetCursorPos(originalCursor.x, originalCursor.y);
    }

    fprintf(output, "width=%d\n", width);
    fprintf(output, "height=%d\n", height);
    fprintf(output, "bits_per_pixel=%d\n", bitsPerPixel);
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
    fprintf(output, "stats_before_ok=%d\n", statsBeforeOk);
    fprintf(output, "stats_after_ok=%d\n", statsAfterOk);
    if (statsBeforeOk && statsAfterOk) {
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
    return fillOk && copyOk && textOk &&
           bitsPerPixel == 32 &&
           testPixel == RGB(0x24, 0x68, 0xac) ? 0 : 1;
}
