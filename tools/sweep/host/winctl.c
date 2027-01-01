/* winctl.c - drive any window inside the wine prefix from a SECOND process.
 *
 * WHAT IT IS FOR
 * Proteus VX has no scripting of its own, and macOS cannot see wine's windows, so the only
 * other way to operate it is to take the user's screen. This does neither: it runs as its own
 * process in the same prefix, finds the target's windows and talks to them directly. Commands
 * arrive a line at a time on stdin and answers go to stdout, so a shell script drives a GUI.
 *
 * Commands: tree | kids <hwnd> [depth] | click <hwnd> | lclick <hwnd> | settext <hwnd> <text>
 *           shot <hwnd> <path.bmp> | close <hwnd> | sleep <ms>
 *           combo <hwnd> | list <hwnd> | tv <hwnd> [max] | tvdbl <hwnd> <hitem>
 *           expand <hwnd> <hitem> | select <hwnd> <hitem> | quit
 *
 * WHY THE CROSS-PROCESS DANCE
 * CB_GETLBTEXT, LVM_GETITEMTEXT and TVM_GETITEM are handed a POINTER, and the control
 * dereferences it in ITS OWN address space. Passing a local buffer silently reads garbage
 * across a process boundary, so `Remote` allocates the buffer inside the owning process with
 * VirtualAllocEx and reads it back with ReadProcessMemory. WM_GETTEXT needs none of this: the
 * window manager marshals it, which is why owner-drawn MFC controls still answer with `kids`.
 *
 * TWO THINGS THAT WILL WASTE AN HOUR
 *   1. EnumWindows only sees the CALLER'S DESKTOP. Start neither this nor the target under
 *      `explorer /desktop=NAME,...` or they land on different desktops and `tree` is empty.
 *   2. SendMessage into a busy or modal target BLOCKS FOREVER. `tvdbl` on a preset hangs while
 *      the app loads that preset's samples. Anything that may arrive mid-load wants
 *      SendMessageTimeout instead.
 *
 * Clean room: this reads the window tree and sends the input a user would. It does not
 * disassemble the plugin or read its tables. See docs/05 and working log section M.4.
 */
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 2
#endif

static void p(const char *f, ...) {
    va_list a; va_start(a, f); vprintf(f, a); va_end(a); fflush(stdout);
}

static void describe(HWND h, int depth) {
    char cls[128] = {0}, txt[512] = {0};
    RECT r = {0};
    GetClassNameA(h, cls, sizeof cls - 1);
    /* WM_GETTEXT so skinned/owner-drawn controls still answer */
    SendMessageTimeoutA(h, WM_GETTEXT, sizeof txt - 1, (LPARAM)txt,
                        SMTO_ABORTIFHUNG, 500, NULL);
    GetWindowRect(h, &r);
    p("%*s%08lX cls=%-22s vis=%d en=%d id=%d rect=%ld,%ld,%ldx%ld txt=\"%s\"\n",
      depth * 2, "", (unsigned long)(UINT_PTR)h, cls,
      IsWindowVisible(h) ? 1 : 0, IsWindowEnabled(h) ? 1 : 0,
      (int)GetWindowLongPtrA(h, GWLP_ID),
      r.left, r.top, r.right - r.left, r.bottom - r.top, txt);
}

static int gDepth;
static BOOL CALLBACK kid(HWND h, LPARAM lp) {
    int d = (int)lp;
    describe(h, d);
    if (d < gDepth) EnumChildWindows(h, kid, (LPARAM)(d + 1));
    return TRUE;
}
static BOOL CALLBACK top(HWND h, LPARAM lp) {
    (void)lp;
    if (!IsWindowVisible(h)) return TRUE;
    RECT r; GetWindowRect(h, &r);
    if (r.right - r.left < 8 || r.bottom - r.top < 8) return TRUE;
    describe(h, 0);
    return TRUE;
}

/* 24-bit BMP of a window, even when it is behind others */
static int shot(HWND h, const char *path) {
    RECT r; if (!GetWindowRect(h, &r)) return 0;
    int w = r.right - r.left, ht = r.bottom - r.top;
    if (w <= 0 || ht <= 0) return 0;
    HDC wdc = GetWindowDC(h), mdc = CreateCompatibleDC(wdc);
    HBITMAP bm = CreateCompatibleBitmap(wdc, w, ht);
    HGDIOBJ old = SelectObject(mdc, bm);
    if (!PrintWindow(h, mdc, PW_RENDERFULLCONTENT)) PrintWindow(h, mdc, 0);
    int stride = ((w * 3 + 3) / 4) * 4;
    unsigned char *bits = malloc((size_t)stride * ht);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -ht;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    GetDIBits(mdc, bm, 0, ht, bits, &bi, DIB_RGB_COLORS);
    FILE *f = fopen(path, "wb");
    if (f) {
        unsigned int dataSz = (unsigned int)stride * ht, fileSz = 54 + dataSz;
        unsigned char hdr[54] = {0};
        hdr[0]='B'; hdr[1]='M';
        memcpy(hdr+2,&fileSz,4); unsigned int off=54; memcpy(hdr+10,&off,4);
        unsigned int ihs=40; memcpy(hdr+14,&ihs,4);
        memcpy(hdr+18,&w,4); int neg=-ht; memcpy(hdr+22,&neg,4);
        unsigned short pl=1,bc=24; memcpy(hdr+26,&pl,2); memcpy(hdr+28,&bc,2);
        memcpy(hdr+34,&dataSz,4);
        fwrite(hdr,1,54,f); fwrite(bits,1,dataSz,f); fclose(f);
    }
    free(bits);
    SelectObject(mdc, old); DeleteObject(bm); DeleteDC(mdc); ReleaseDC(h, wdc);
    return f != NULL;
}


/* ---- cross-process control reading: the control's buffer must live in ITS process ---- */
typedef struct { HANDLE proc; void *mem; } Remote;
static int remoteOpen(HWND h, Remote *r, SIZE_T sz) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    r->proc = OpenProcess(PROCESS_VM_OPERATION|PROCESS_VM_READ|PROCESS_VM_WRITE|PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!r->proc) return 0;
    r->mem = VirtualAllocEx(r->proc, NULL, sz, MEM_COMMIT|MEM_RESERVE, PAGE_READWRITE);
    if (!r->mem) { CloseHandle(r->proc); return 0; }
    return 1;
}
static void remoteClose(Remote *r) {
    if (r->mem) VirtualFreeEx(r->proc, r->mem, 0, MEM_RELEASE);
    if (r->proc) CloseHandle(r->proc);
}

static void comboDump(HWND h) {
    int n = (int)SendMessageA(h, CB_GETCOUNT, 0, 0);
    int cur = (int)SendMessageA(h, CB_GETCURSEL, 0, 0);
    p("count=%d cursel=%d\n", n, cur);
    if (n <= 0) return;
    Remote r; if (!remoteOpen(h, &r, 1024)) { p("FAIL remote\n"); return; }
    for (int i = 0; i < n; i++) {
        SendMessageA(h, CB_GETLBTEXT, i, (LPARAM)r.mem);
        char buf[1024] = {0}; SIZE_T got = 0;
        ReadProcessMemory(r.proc, r.mem, buf, sizeof buf - 1, &got);
        buf[sizeof buf - 1] = 0;
        p("[%d]%s %s\n", i, i == cur ? "*" : "", buf);
    }
    remoteClose(&r);
}

static void listDump(HWND h) {
    int n = (int)SendMessageA(h, LVM_GETITEMCOUNT, 0, 0);
    p("items=%d\n", n);
    if (n <= 0) return;
    Remote r; if (!remoteOpen(h, &r, sizeof(LVITEMA) + 1024)) { p("FAIL remote\n"); return; }
    char *txt = (char*)r.mem + sizeof(LVITEMA);
    for (int i = 0; i < n && i < 400; i++) {
        for (int sub = 0; sub < 4; sub++) {
            LVITEMA it = {0};
            it.mask = LVIF_TEXT; it.iItem = i; it.iSubItem = sub;
            it.pszText = txt; it.cchTextMax = 1024;
            WriteProcessMemory(r.proc, r.mem, &it, sizeof it, NULL);
            SendMessageA(h, LVM_GETITEMTEXTA, i, (LPARAM)r.mem);
            char buf[1024] = {0}; SIZE_T got = 0;
            ReadProcessMemory(r.proc, txt, buf, sizeof buf - 1, &got);
            buf[sizeof buf - 1] = 0;
            if (sub == 0) p("[%d] %s", i, buf);
            else if (buf[0]) p(" | %s", buf);
        }
        p("\n");
    }
    remoteClose(&r);
}

static void treeWalk(HWND h, Remote *r, HTREEITEM it, int depth, int *budget) {
    char *txt = (char*)r->mem + sizeof(TVITEMA);
    while (it && *budget > 0) {
        TVITEMA ti = {0};
        ti.mask = TVIF_TEXT | TVIF_HANDLE | TVIF_CHILDREN;
        ti.hItem = it; ti.pszText = txt; ti.cchTextMax = 512;
        WriteProcessMemory(r->proc, r->mem, &ti, sizeof ti, NULL);
        if (SendMessageA(h, TVM_GETITEMA, 0, (LPARAM)r->mem)) {
            char buf[512] = {0}; SIZE_T got = 0;
            ReadProcessMemory(r->proc, txt, buf, sizeof buf - 1, &got);
            buf[sizeof buf - 1] = 0;
            TVITEMA back = {0};
            ReadProcessMemory(r->proc, r->mem, &back, sizeof back, &got);
            p("%*s%08lX %s%s\n", depth * 2, "", (unsigned long)(UINT_PTR)it,
              buf, back.cChildren ? " [+]" : "");
            (*budget)--;
            if (back.cChildren && depth < 3) {
                HTREEITEM kid = (HTREEITEM)SendMessageA(h, TVM_GETNEXTITEM, TVGN_CHILD, (LPARAM)it);
                if (kid) treeWalk(h, r, kid, depth + 1, budget);
            }
        }
        it = (HTREEITEM)SendMessageA(h, TVM_GETNEXTITEM, TVGN_NEXT, (LPARAM)it);
    }
}

static void treeDump(HWND h, int budget) {
    Remote r; if (!remoteOpen(h, &r, sizeof(TVITEMA) + 1024)) { p("FAIL remote\n"); return; }
    HTREEITEM root = (HTREEITEM)SendMessageA(h, TVM_GETNEXTITEM, TVGN_ROOT, 0);
    if (!root) p("(empty tree)\n");
    treeWalk(h, &r, root, 0, &budget);
    remoteClose(&r);
}


static void tvDblClick(HWND h, HTREEITEM it) {
    Remote r; if (!remoteOpen(h, &r, 256)) { p("FAIL remote\n"); return; }
    RECT rc = {0};
    memcpy(&rc, &it, sizeof it);   /* TVM_GETITEMRECT takes hItem in the RECT's first field */
    WriteProcessMemory(r.proc, r.mem, &rc, sizeof rc, NULL);
    if (SendMessageA(h, TVM_GETITEMRECT, TRUE, (LPARAM)r.mem)) {
        SIZE_T got = 0;
        ReadProcessMemory(r.proc, r.mem, &rc, sizeof rc, &got);
        LPARAM pos = MAKELPARAM((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
        SendMessageA(h, TVM_SELECTITEM, TVGN_CARET, (LPARAM)it);
        SendMessageA(h, WM_LBUTTONDOWN, MK_LBUTTON, pos);
        SendMessageA(h, WM_LBUTTONUP, 0, pos);
        SendMessageA(h, WM_LBUTTONDBLCLK, MK_LBUTTON, pos);
        SendMessageA(h, WM_LBUTTONUP, 0, pos);
        p("ok dblclick at %ld,%ld\n", (rc.left+rc.right)/2, (rc.top+rc.bottom)/2);
    } else p("FAIL itemrect\n");
    remoteClose(&r);
}


/* ---- the menu bar -------------------------------------------------------------------
 *
 * Added for ADR 0003 part 1. Proteus VX's preset editor opens on its Globals page and the
 * FILTER TYPE NAME -- the one thing the filter-code mapping needs -- is on a page reached
 * through the app's own menus. Its window renders through Wine's Metal backend, so BitBlt
 * returns a black bitmap and there is nothing to look at; the menu is the only handle on
 * navigation that does not need a picture of the screen.
 */
static void menuDump(HMENU m, int depth) {
    if (m == NULL) return;
    const int n = GetMenuItemCount(m);
    for (int i = 0; i < n; ++i) {
        char txt[256] = {0};
        GetMenuStringA(m, (UINT)i, txt, (int)sizeof txt - 1, MF_BYPOSITION);
        const UINT id = GetMenuItemID(m, i);
        HMENU sub = GetSubMenu(m, i);
        for (int d = 0; d < depth; ++d) p("  ");
        if (sub != NULL) p("[sub] \"%s\"\n", txt);
        else             p("id=%-6u \"%s\"\n", id, txt);
        if (sub != NULL && depth < 3) menuDump(sub, depth + 1);
    }
}


/* ---- toolbars -----------------------------------------------------------------------
 *
 * Proteus VX has no menu bar -- it is skinned -- but its view switching runs through a
 * standard ToolbarWindow32, and a toolbar will tell you its buttons' command ids. Those
 * ids are what `cmd` posts, which is how a skinned app is navigated without a picture of
 * its screen to click on. Same cross-process trick as the tree and list readers: the
 * TBBUTTON has to be allocated inside the owning process.
 */
static void tbDump(HWND h) {
    const int n = (int)SendMessageA(h, TB_BUTTONCOUNT, 0, 0);
    p("buttons=%d\n", n);
    if (n <= 0) return;
    Remote r;
    if (!remoteOpen(h, &r, sizeof(TBBUTTON) + 512)) { p("FAIL remote\n"); return; }
    for (int i = 0; i < n; ++i) {
        TBBUTTON b;
        memset(&b, 0, sizeof b);
        if (SendMessageA(h, TB_GETBUTTON, (WPARAM)i, (LPARAM)r.mem)) {
            SIZE_T got = 0;
            ReadProcessMemory(r.proc, r.mem, &b, sizeof b, &got);
        }
        char txt[256] = {0};
        /* TB_GETBUTTONTEXTA writes into the caller's buffer, so it needs the remote one too. */
        void *tbuf = (char *)r.mem + sizeof(TBBUTTON);
        const int len = (int)SendMessageA(h, TB_GETBUTTONTEXTA, (WPARAM)b.idCommand, (LPARAM)tbuf);
        if (len > 0 && len < 250) {
            SIZE_T got = 0;
            ReadProcessMemory(r.proc, tbuf, txt, (SIZE_T)len, &got);
            txt[len] = 0;
        }
        p("[%d] id=%-6d state=%02X style=%02X \"%s\"\n",
          i, (int)b.idCommand, (unsigned)b.fsState, (unsigned)b.fsStyle, txt);
    }
    remoteClose(&r);
}

int main(void) {
    char line[1024];
    setvbuf(stdout, NULL, _IONBF, 0);
    p("winctl ready\n");
    while (fgets(line, sizeof line, stdin)) {
        char cmd[32] = {0}; unsigned long hv = 0; char arg[768] = {0};
        int n = sscanf(line, "%31s %lx %767[^\n]", cmd, &hv, arg);
        HWND h = (HWND)(UINT_PTR)hv;
        if (!strcmp(cmd, "quit")) break;
        else if (!strcmp(cmd, "tree")) { EnumWindows(top, 0); p("ok\n"); }
        else if (!strcmp(cmd, "menu")) { menuDump(GetMenu(h), 0); p("ok\n"); }
        else if (!strcmp(cmd, "tb")) { tbDump(h); p("ok\n"); }
        else if (!strcmp(cmd, "cmd")) {
            PostMessageA(h, WM_COMMAND, (WPARAM)strtoul(arg, 0, 10), 0);
            p("ok cmd %s\n", arg);
        }
        else if (!strcmp(cmd, "kids")) {
            gDepth = (n >= 3) ? atoi(arg) : 2;
            if (gDepth < 1) gDepth = 1;
            describe(h, 0); EnumChildWindows(h, kid, 1); p("ok\n");
        }
        else if (!strcmp(cmd, "click")) {
            SendMessageA(h, BM_CLICK, 0, 0); p("ok click %08lX\n", hv);
        }
        else if (!strcmp(cmd, "lclick")) {
            SendMessageA(h, WM_LBUTTONDOWN, MK_LBUTTON, 0);
            SendMessageA(h, WM_LBUTTONUP, 0, 0); p("ok lclick %08lX\n", hv);
        }
        else if (!strcmp(cmd, "settext")) {
            SendMessageA(h, WM_SETTEXT, 0, (LPARAM)arg); p("ok settext\n");
        }
        else if (!strcmp(cmd, "shot")) {
            p("%s\n", shot(h, arg) ? "ok shot" : "FAIL shot");
        }
        else if (!strcmp(cmd, "close")) {
            PostMessageA(h, WM_CLOSE, 0, 0); p("ok close\n");
        }
        else if (!strcmp(cmd, "sleep")) { Sleep(hv ? (DWORD)hv : 500); p("ok\n"); }
        else if (!strcmp(cmd, "combo")) { comboDump(h); p("ok\n"); }
        else if (!strcmp(cmd, "list"))  { listDump(h);  p("ok\n"); }
        else if (!strcmp(cmd, "tv"))    { treeDump(h, (n >= 3) ? atoi(arg) : 200); p("ok\n"); }
        else if (!strcmp(cmd, "expand")){ SendMessageA(h, TVM_EXPAND, TVE_EXPAND, (LPARAM)(UINT_PTR)strtoul(arg,0,16)); p("ok\n"); }
        else if (!strcmp(cmd, "select")){ SendMessageA(h, TVM_SELECTITEM, TVGN_CARET, (LPARAM)(UINT_PTR)strtoul(arg,0,16)); p("ok\n"); }
        else if (!strcmp(cmd, "tvdbl")) { tvDblClick(h, (HTREEITEM)(UINT_PTR)strtoul(arg,0,16)); }
        else p("? %s\n", cmd);
    }
    return 0;
}
