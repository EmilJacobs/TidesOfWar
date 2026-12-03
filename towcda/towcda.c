/*
 * towcda: an MCI "cdaudio" driver that plays the CD audio tracks of Tides of War
 * from WAV files (track02.wav ... in one directory per CD), for Wine, where the
 * game's CD is a directory and not a device.
 *
 * Which CD is "in the drive": the game looks for B:\BaggX_1 (CD 1) or
 * B:\BaggX_2 (CD 2) before a mission; the driver hooks FindFirstFileA in the
 * import table of the main module and takes the CD of the last successful
 * lookup. The CD directories come from towcda.ini next to this DLL:
 *
 *   [towcda]
 *   disc1=Z:\path\to\cd1      (directory with track02.wav ...)
 *   disc2=Z:\path\to\cd2
 *   data1=195733              (frames of the data track, track 1, per CD)
 *   data2=199829
 *   log=0                     (1: towcda.log next to the DLL)
 *
 * Positions are kept in CD frames (1/75 s, 2352 bytes of 44.1 kHz 16-bit
 * stereo) on one disc address line: track 1 (data) first, then each WAV.
 *
 * Registered as HKLM\Software\Microsoft\Windows NT\CurrentVersion\MCI
 * CDAudio=T:\towcda.dll (both registry views). Wine's winmm looks up MCI
 * drivers in the section "MCI" (registry first, then system.ini), not "MCI32",
 * and cuts the driver name at the first space, so the path must have none.
 *
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define FRAME_BYTES   2352
#define MAX_TRACKS    99
#define NBUF          4
#define BUF_FRAMES    25 /* 1/3 s per buffer */

static HINSTANCE g_inst;
static char g_dir[MAX_PATH];
static char g_ini[MAX_PATH];
static int g_log;
static CRITICAL_SECTION g_cs;

/* disc layout */
static int g_disc = 1;          /* CD the game found last */
static int g_loaded_disc;       /* CD the table below describes */
static int g_ntracks;           /* including the data track */
static DWORD g_start[MAX_TRACKS + 2]; /* frame start of track n (1-based) */
static DWORD g_len[MAX_TRACKS + 2];
static char g_path[MAX_TRACKS + 2][MAX_PATH];

/* device state */
static UINT g_devid;
static DWORD g_format = MCI_FORMAT_MSF;
static DWORD g_pos;             /* current position in frames (when not playing) */
static int g_mode = MCI_MODE_STOP;

/* playback */
static HANDLE g_thread;
static HANDLE g_stop_event;
static HANDLE g_pause_event;     /* set = running, reset = paused */
static volatile LONG g_played;   /* frames played since g_play_from */
static DWORD g_play_from, g_play_to;
static HWND g_notify_hwnd;
static volatile LONG g_notify;    /* a pending MCI_NOTIFY for the running play */
static volatile LONG g_completed; /* the thread reached g_play_to */

static void tlog(const char *fmt, ...)
{
    if (!g_log)
        return;
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%stowcda.log", g_dir);
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void load_disc(int disc)
{
    char key[16], dir[MAX_PATH];
    snprintf(key, sizeof(key), "disc%d", disc);
    GetPrivateProfileStringA("towcda", key, "", dir, sizeof(dir), g_ini);
    snprintf(key, sizeof(key), "data%d", disc);
    DWORD data = GetPrivateProfileIntA("towcda", key, 150 * 75, g_ini);

    g_ntracks = 1;
    g_start[1] = 0;
    g_len[1] = data;
    g_path[1][0] = 0;
    DWORD pos = data;
    for (int t = 2; t <= MAX_TRACKS; t++) {
        char p[MAX_PATH];
        snprintf(p, sizeof(p), "%s\\track%02d.wav", dir, t);
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExA(p, GetFileExInfoStandard, &a))
            break;
        DWORD bytes = a.nFileSizeLow > 44 ? a.nFileSizeLow - 44 : 0;
        g_ntracks = t;
        g_start[t] = pos;
        g_len[t] = bytes / FRAME_BYTES;
        strcpy(g_path[t], p);
        pos += g_len[t];
    }
    g_start[g_ntracks + 1] = pos;
    g_loaded_disc = disc;
    tlog("disc %d: %s, %d tracks, %lu frames", disc, dir, g_ntracks, (unsigned long)pos);
}

static void ensure_disc(void)
{
    if (g_loaded_disc != g_disc)
        load_disc(g_disc);
}

static DWORD disc_end(void)
{
    return g_start[g_ntracks + 1];
}

static int track_of(DWORD frame)
{
    for (int t = g_ntracks; t >= 1; t--)
        if (frame >= g_start[t])
            return t;
    return 1;
}

/* frames <-> time format; MSF and milliseconds are absolute disc addresses */
static DWORD to_format(DWORD frame)
{
    switch (g_format) {
    case MCI_FORMAT_MILLISECONDS:
        return (DWORD)((ULONGLONG)frame * 1000 / 75);
    case MCI_FORMAT_TMSF: {
        int t = track_of(frame);
        DWORD r = frame - g_start[t];
        return MCI_MAKE_TMSF(t, r / (60 * 75), (r / 75) % 60, r % 75);
    }
    default: /* MSF */
        frame += 150;
        return MCI_MAKE_MSF(frame / (60 * 75), (frame / 75) % 60, frame % 75);
    }
}

static DWORD from_format(DWORD v)
{
    switch (g_format) {
    case MCI_FORMAT_MILLISECONDS:
        return (DWORD)((ULONGLONG)v * 75 / 1000);
    case MCI_FORMAT_TMSF: {
        int t = MCI_TMSF_TRACK(v);
        if (t < 1)
            t = 1;
        if (t > g_ntracks)
            return disc_end();
        return g_start[t] + MCI_TMSF_MINUTE(v) * 60 * 75 + MCI_TMSF_SECOND(v) * 75 + MCI_TMSF_FRAME(v);
    }
    default: {
        DWORD f = MCI_MSF_MINUTE(v) * 60 * 75 + MCI_MSF_SECOND(v) * 75 + MCI_MSF_FRAME(v);
        return f >= 150 ? f - 150 : 0;
    }
    }
}

static DWORD current_pos(void)
{
    if (g_thread && (g_mode == MCI_MODE_PLAY || g_mode == MCI_MODE_PAUSE))
        return g_play_from + (DWORD)g_played;
    return g_pos;
}

/* ---- playback thread ---- */

static DWORD WINAPI play_thread(LPVOID arg)
{
    (void)arg;
    WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0};
    HANDLE done = CreateEventA(NULL, FALSE, FALSE, NULL);
    HWAVEOUT wo;
    int completed = 0;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)done, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        tlog("waveOutOpen failed");
        CloseHandle(done);
        return 0;
    }
    static char data[NBUF][BUF_FRAMES * FRAME_BYTES];
    WAVEHDR hdr[NBUF];
    DWORD frames[NBUF];
    memset(hdr, 0, sizeof(hdr));
    for (int i = 0; i < NBUF; i++) {
        hdr[i].lpData = data[i];
        hdr[i].dwBufferLength = sizeof(data[i]);
        waveOutPrepareHeader(wo, &hdr[i], sizeof(hdr[i]));
        hdr[i].dwFlags |= WHDR_DONE;
        frames[i] = 0;
    }

    DWORD next = g_play_from; /* next frame to queue */
    HANDLE file = INVALID_HANDLE_VALUE;
    int file_track = 0;
    int queued = 0;
    int paused = 0;

    for (;;) {
        if (WaitForSingleObject(g_stop_event, 0) == WAIT_OBJECT_0)
            break;
        if (WaitForSingleObject(g_pause_event, 0) != WAIT_OBJECT_0) {
            if (!paused) {
                waveOutPause(wo);
                paused = 1;
            }
            HANDLE w[2] = {g_stop_event, g_pause_event};
            WaitForMultipleObjects(2, w, FALSE, INFINITE);
            continue;
        }
        if (paused) {
            waveOutRestart(wo);
            paused = 0;
        }
        /* collect finished buffers, queue new ones */
        for (int i = 0; i < NBUF; i++) {
            if (!(hdr[i].dwFlags & WHDR_DONE))
                continue;
            if (frames[i]) {
                InterlockedExchangeAdd(&g_played, (LONG)frames[i]);
                frames[i] = 0;
                queued--;
            }
            if (next >= g_play_to)
                continue;
            int t = track_of(next);
            if (t < 2) { /* data track: skip to the first audio track */
                next = g_ntracks >= 2 ? g_start[2] : g_play_to;
                InterlockedExchange(&g_played, (LONG)(next - g_play_from));
                continue;
            }
            if (t != file_track) {
                if (file != INVALID_HANDLE_VALUE)
                    CloseHandle(file);
                file = CreateFileA(g_path[t], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
                file_track = t;
                tlog("play track %d from frame %lu: %s", t, (unsigned long)(next - g_start[t]),
                     file == INVALID_HANDLE_VALUE ? "open failed" : g_path[t]);
            }
            DWORD n = BUF_FRAMES;
            DWORD track_end = g_start[t] + g_len[t];
            if (next + n > track_end)
                n = track_end - next;
            if (next + n > g_play_to)
                n = g_play_to - next;
            DWORD got = 0;
            if (file != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER off;
                off.QuadPart = 44 + (LONGLONG)(next - g_start[t]) * FRAME_BYTES;
                SetFilePointerEx(file, off, NULL, FILE_BEGIN);
                ReadFile(file, data[i], n * FRAME_BYTES, &got, NULL);
            }
            if (got < n * FRAME_BYTES)
                memset(data[i] + got, 0, n * FRAME_BYTES - got);
            hdr[i].dwBufferLength = n * FRAME_BYTES;
            hdr[i].dwFlags &= ~WHDR_DONE;
            frames[i] = n;
            next += n;
            waveOutWrite(wo, &hdr[i], sizeof(hdr[i]));
            queued++;
        }
        if (queued == 0 && next >= g_play_to) {
            completed = 1;
            break;
        }
        HANDLE w[2] = {g_stop_event, done};
        WaitForMultipleObjects(2, w, FALSE, 200);
    }

    waveOutReset(wo);
    for (int i = 0; i < NBUF; i++)
        waveOutUnprepareHeader(wo, &hdr[i], sizeof(hdr[i]));
    waveOutClose(wo);
    CloseHandle(done);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);

    /* No lock here: the main thread may hold g_cs while it waits for this thread. */
    if (completed && WaitForSingleObject(g_stop_event, 0) != WAIT_OBJECT_0) {
        InterlockedExchange(&g_completed, 1);
        tlog("play completed at frame %lu", (unsigned long)g_play_to);
        if (InterlockedExchange(&g_notify, 0) && g_notify_hwnd)
            mciDriverNotify(g_notify_hwnd, g_devid, MCI_NOTIFY_SUCCESSFUL);
    }
    return 0;
}

/* Called with g_cs held: a thread that finished on its own becomes "stopped at the end". */
static void sync_completed(void)
{
    if (!g_thread || !InterlockedExchange(&g_completed, 0))
        return;
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = NULL;
    g_pos = g_play_to;
    g_mode = MCI_MODE_STOP;
}

static void stop_playback(UINT notify_status)
{
    sync_completed();
    if (!g_thread)
        return;
    DWORD pos = current_pos();
    SetEvent(g_stop_event);
    SetEvent(g_pause_event);
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = NULL;
    g_pos = pos;
    if (g_mode == MCI_MODE_PLAY || g_mode == MCI_MODE_PAUSE)
        g_mode = MCI_MODE_STOP;
    if (InterlockedExchange(&g_notify, 0) && g_notify_hwnd)
        mciDriverNotify(g_notify_hwnd, g_devid, notify_status);
}

static void start_playback(DWORD from, DWORD to, DWORD flags, DWORD_PTR callback)
{
    stop_playback(MCI_NOTIFY_SUPERSEDED);
    g_play_from = from;
    g_play_to = to;
    g_played = 0;
    g_completed = 0;
    g_notify_hwnd = (HWND)callback;
    g_notify = (flags & MCI_NOTIFY) != 0;
    ResetEvent(g_stop_event);
    SetEvent(g_pause_event);
    g_mode = MCI_MODE_PLAY;
    g_thread = CreateThread(NULL, 0, play_thread, NULL, 0, NULL);
}

static void notify_now(DWORD flags, DWORD_PTR callback)
{
    if ((flags & MCI_NOTIFY) && callback)
        mciDriverNotify((HWND)callback, g_devid, MCI_NOTIFY_SUCCESSFUL);
}

/* ---- MCI commands ---- */

static DWORD cmd_status(DWORD flags, LPMCI_STATUS_PARMS p)
{
    if (!p || !(flags & MCI_STATUS_ITEM))
        return MCIERR_MISSING_PARAMETER;
    ensure_disc();
    int track = (flags & MCI_TRACK) ? (int)p->dwTrack : 0;
    if ((flags & MCI_TRACK) && (track < 1 || track > g_ntracks))
        return MCIERR_OUTOFRANGE;
    switch (p->dwItem) {
    case MCI_STATUS_LENGTH:
        if (track) {
            DWORD l = g_len[track];
            p->dwReturn = g_format == MCI_FORMAT_MILLISECONDS
                              ? (DWORD)((ULONGLONG)l * 1000 / 75)
                              : MCI_MAKE_MSF(l / (60 * 75), (l / 75) % 60, l % 75);
        } else {
            DWORD l = disc_end();
            p->dwReturn = g_format == MCI_FORMAT_MILLISECONDS
                              ? (DWORD)((ULONGLONG)l * 1000 / 75)
                              : MCI_MAKE_MSF(l / (60 * 75), (l / 75) % 60, l % 75);
        }
        break;
    case MCI_STATUS_POSITION:
        if (flags & MCI_STATUS_START)
            p->dwReturn = to_format(0);
        else if (track)
            p->dwReturn = to_format(g_start[track]);
        else
            p->dwReturn = to_format(current_pos());
        break;
    case MCI_STATUS_NUMBER_OF_TRACKS:
        p->dwReturn = g_ntracks;
        break;
    case MCI_STATUS_MODE:
        p->dwReturn = g_mode;
        break;
    case MCI_STATUS_MEDIA_PRESENT:
        p->dwReturn = TRUE;
        break;
    case MCI_STATUS_TIME_FORMAT:
        p->dwReturn = g_format;
        break;
    case MCI_STATUS_READY:
        p->dwReturn = TRUE;
        break;
    case MCI_STATUS_CURRENT_TRACK:
        p->dwReturn = track_of(current_pos());
        break;
    case MCI_CDA_STATUS_TYPE_TRACK:
        if (!track)
            return MCIERR_MISSING_PARAMETER;
        p->dwReturn = track == 1 ? MCI_CDA_TRACK_OTHER : MCI_CDA_TRACK_AUDIO;
        break;
    default:
        return MCIERR_UNSUPPORTED_FUNCTION;
    }
    return 0;
}

static DWORD handle_mci(UINT msg, DWORD flags, DWORD_PTR parms)
{
    DWORD_PTR callback = parms ? ((LPMCI_GENERIC_PARMS)parms)->dwCallback : 0;
    DWORD ret = 0;
    EnterCriticalSection(&g_cs);
    sync_completed();
    switch (msg) {
    case MCI_OPEN_DRIVER:
        ensure_disc();
        g_mode = MCI_MODE_STOP;
        g_pos = 0;
        notify_now(flags, callback);
        break;
    case MCI_CLOSE_DRIVER:
        stop_playback(MCI_NOTIFY_ABORTED);
        notify_now(flags, callback);
        break;
    case MCI_SET: {
        LPMCI_SET_PARMS p = (LPMCI_SET_PARMS)parms;
        if ((flags & MCI_SET_TIME_FORMAT) && p) {
            if (p->dwTimeFormat != MCI_FORMAT_MSF && p->dwTimeFormat != MCI_FORMAT_TMSF &&
                p->dwTimeFormat != MCI_FORMAT_MILLISECONDS)
                ret = MCIERR_BAD_TIME_FORMAT;
            else
                g_format = p->dwTimeFormat;
        }
        if (!ret)
            notify_now(flags, callback);
        break;
    }
    case MCI_STATUS:
        ret = cmd_status(flags, (LPMCI_STATUS_PARMS)parms);
        if (!ret)
            notify_now(flags, callback);
        break;
    case MCI_GETDEVCAPS: {
        LPMCI_GETDEVCAPS_PARMS p = (LPMCI_GETDEVCAPS_PARMS)parms;
        if (!p || !(flags & MCI_GETDEVCAPS_ITEM)) {
            ret = MCIERR_MISSING_PARAMETER;
            break;
        }
        switch (p->dwItem) {
        case MCI_GETDEVCAPS_CAN_PLAY:
        case MCI_GETDEVCAPS_HAS_AUDIO:
        case MCI_GETDEVCAPS_CAN_EJECT:
            p->dwReturn = TRUE;
            break;
        case MCI_GETDEVCAPS_DEVICE_TYPE:
            p->dwReturn = MCI_DEVTYPE_CD_AUDIO;
            break;
        default:
            p->dwReturn = FALSE;
            break;
        }
        notify_now(flags, callback);
        break;
    }
    case MCI_SEEK: {
        LPMCI_SEEK_PARMS p = (LPMCI_SEEK_PARMS)parms;
        ensure_disc();
        stop_playback(MCI_NOTIFY_ABORTED);
        if (flags & MCI_SEEK_TO_START)
            g_pos = 0;
        else if (flags & MCI_SEEK_TO_END)
            g_pos = disc_end();
        else if ((flags & MCI_TO) && p)
            g_pos = from_format(p->dwTo);
        if (g_pos > disc_end())
            g_pos = disc_end();
        g_mode = MCI_MODE_STOP;
        tlog("seek to frame %lu (track %d)", (unsigned long)g_pos, track_of(g_pos));
        notify_now(flags, callback);
        break;
    }
    case MCI_PLAY: {
        LPMCI_PLAY_PARMS p = (LPMCI_PLAY_PARMS)parms;
        ensure_disc();
        DWORD from = current_pos();
        DWORD to = disc_end();
        if ((flags & MCI_FROM) && p)
            from = from_format(p->dwFrom);
        if ((flags & MCI_TO) && p)
            to = from_format(p->dwTo);
        if (to > disc_end())
            to = disc_end();
        tlog("play disc %d frames %lu..%lu (track %d), flags 0x%lx", g_loaded_disc, (unsigned long)from,
             (unsigned long)to, track_of(from), (unsigned long)flags);
        if (from >= to) {
            g_pos = from;
            notify_now(flags, callback);
            break;
        }
        start_playback(from, to, flags, callback);
        break;
    }
    case MCI_PAUSE:
        if (g_mode == MCI_MODE_PLAY) {
            ResetEvent(g_pause_event);
            g_mode = MCI_MODE_PAUSE;
        }
        notify_now(flags, callback);
        break;
    case MCI_RESUME:
        if (g_mode == MCI_MODE_PAUSE) {
            SetEvent(g_pause_event);
            g_mode = MCI_MODE_PLAY;
        }
        notify_now(flags, callback);
        break;
    case MCI_STOP:
        stop_playback(MCI_NOTIFY_ABORTED);
        g_mode = MCI_MODE_STOP;
        notify_now(flags, callback);
        break;
    default:
        tlog("unsupported MCI message 0x%x flags 0x%lx", msg, (unsigned long)flags);
        ret = MCIERR_UNSUPPORTED_FUNCTION;
        break;
    }
    LeaveCriticalSection(&g_cs);
    if (msg != MCI_STATUS)
        tlog("MCI 0x%x flags 0x%lx -> %lu", msg, (unsigned long)flags, (unsigned long)ret);
    return ret;
}

/* ---- disc detection: FindFirstFileA of the game ---- */

typedef HANDLE(WINAPI *find_first_fn)(LPCSTR, LPWIN32_FIND_DATAA);
static find_first_fn g_find_first;

static HANDLE WINAPI hook_find_first(LPCSTR name, LPWIN32_FIND_DATAA data)
{
    HANDLE h = g_find_first(name, data);
    if (h != INVALID_HANDLE_VALUE && name) {
        const char *p = strstr(name, "BaggX_");
        if (!p)
            p = strstr(name, "baggx_");
        if (p && (p[6] == '1' || p[6] == '2') && (p[7] == 0 || p[7] == '\\')) {
            int disc = p[6] - '0';
            if (disc != g_disc) {
                tlog("game found %s: CD %d", name, disc);
                g_disc = disc;
            }
        }
    }
    return h;
}

static void hook_imports(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir->VirtualAddress)
        return;
    g_find_first = (find_first_fn)(void (*)(void))GetProcAddress(GetModuleHandleA("kernel32.dll"), "FindFirstFileA");
    int hooked = 0;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); d->Name; d++) {
        if (_stricmp((char *)(base + d->Name), "kernel32.dll"))
            continue;
        IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        for (; iat->u1.Function; iat++, names++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (strcmp((char *)ibn->Name, "FindFirstFileA"))
                continue;
            DWORD old;
            if (VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), PAGE_READWRITE, &old)) {
                iat->u1.Function = (DWORD_PTR)hook_find_first;
                VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), old, &old);
                hooked++;
            }
        }
    }
    tlog("FindFirstFileA hooked in %d import slot(s)", hooked);
}

/* ---- driver entry ---- */

LRESULT CALLBACK DriverProc(DWORD_PTR id, HDRVR drv, UINT msg, LPARAM p1, LPARAM p2)
{
    (void)drv;
    switch (msg) {
    case DRV_LOAD:
    case DRV_FREE:
    case DRV_ENABLE:
    case DRV_DISABLE:
    case DRV_INSTALL:
    case DRV_REMOVE:
        return 1;
    case DRV_OPEN: {
        LPMCI_OPEN_DRIVER_PARMS mp = (LPMCI_OPEN_DRIVER_PARMS)p2;
        if (!mp)
            return 1;
        mp->wType = MCI_DEVTYPE_CD_AUDIO;
        mp->wCustomCommandTable = MCI_NO_COMMAND_TABLE;
        g_devid = mp->wDeviceID;
        tlog("open, device id %u", g_devid);
        return mp->wDeviceID;
    }
    case DRV_CLOSE:
        return 1;
    case DRV_QUERYCONFIGURE:
        return 0;
    case DRV_CONFIGURE:
        return DRVCNF_OK;
    }
    if (msg >= DRV_MCI_FIRST && msg <= DRV_MCI_LAST && id)
        return handle_mci(msg, (DWORD)p1, (DWORD_PTR)p2);
    return DefDriverProc(id, drv, msg, p1, p2);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_inst = inst;
        DisableThreadLibraryCalls(inst);
        GetModuleFileNameA(inst, g_dir, sizeof(g_dir));
        char *slash = strrchr(g_dir, '\\');
        if (slash)
            slash[1] = 0;
        snprintf(g_ini, sizeof(g_ini), "%stowcda.ini", g_dir);
        g_log = GetPrivateProfileIntA("towcda", "log", 0, g_ini);
        InitializeCriticalSection(&g_cs);
        g_stop_event = CreateEventA(NULL, TRUE, FALSE, NULL);
        g_pause_event = CreateEventA(NULL, TRUE, TRUE, NULL);
        tlog("towcda loaded from %s", g_dir);
        hook_imports();
    }
    return TRUE;
}
