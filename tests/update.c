// Standalone updater tests. No package is ever installed or launched.
#include "../windows/update.c"
#include <assert.h>

#define ROOT "https://github.com" RELEASES
#define SETUP "MonitorInput-Setup-2.10.1.exe"
#define GOOD_TAG ROOT "tag/v2.10.1"
#define SUM "61f96cd93c1d4e3e7ce49c063da0862fb5504ded234721d98e7bbd89a7ba1ca0"
#define API_JSON "{\"tag_name\":\"v2.10.1\",\"assets\":[{\"browser_download_url\":\"" ROOT "download/v2.10.1/" SETUP "\"}]}"
static int calls[4],error=403,badFile;
static const char *target=GOOD_TAG,*json=API_JSON,*sums=SUM "  " SETUP "\n";

static void mock(enum Endpoint route,const WCHAR *path,Response *r) {
    calls[route]++;
    r->status=200;
    if (route==API) {
        assert(!wcscmp(path,GH_API_PATH));
        r->status=error;
        if (error==200) r->body=(BYTE *)_strdup(json);
        else r->retryAt=time(NULL)+83;
    } else if (route==WEB) {
        assert(!wcscmp(path,GH_WEB_PATH));
        r->status=target ? 302 : 503;
        if (target) strcpy(r->location,target);
    } else if (route==CHECKSUM) {
        assert(!wcscmp(path,L"" RELEASES "download/v2.10.1/SHA256SUMS.txt"));
        r->body=(BYTE *)_strdup(sums);
    } else {
        assert(!wcscmp(path,L"" RELEASES "download/v2.10.1/" SETUP));
        r->body=calloc(1,65536);
        r->body[0]='M';r->body[1]='Z';
        r->size=65536;
        if (badFile==1) r->body[10]=42;
        if (badFile==2) r->size--;
        if (badFile==3) r->status=404;
        if (badFile==4) r->body[0]='<';
    }
}

static void tests(void) {
    assert(retryTime(100,L"120",L"")>220);
    assert(retryTime(100,L"",L"430")>430);
    assert(retryTime(100,L"Thu, 01 Jan 1970 00:05:00 GMT",L"")>300);
    assert(retryTime(100,L"invalid",L"")>=160);
    UpdateOnlineInfo info;
    time_t retry=0;
    error=200;
    assert(checkLatest("2.9.9",&info,mock,&retry) && info.hasUpdate && info.isSetup);
    assert(!info.viaRelease && !calls[WEB] && !strcmp(info.version,"2.10.1"));
    assert(checkLatest("v2.10.1",&info,mock,&retry) && !info.hasUpdate && !calls[WEB]);
    assert(checkLatest("3.0.0",&info,mock,&retry) && !info.hasUpdate && !calls[WEB]);
    json="{\"tag_name\":\"v2.10.1\",\"assets\":[]}";
    assert(checkLatest("2.4.0",&info,mock,&retry) && info.viaRelease && info.hasUpdate);
    json="<html>temporarily unavailable</html>";
    assert(checkLatest("2.4.0",&info,mock,&retry) && info.viaRelease);
    json=API_JSON;
    int errors[]={403,429,500,0};
    for (int i=0;i<4;i++) {
        int seen=calls[API];
        error=errors[i];
        retry=0;
        assert(checkLatest("2.4.0",&info,mock,&retry) && info.viaRelease && info.hasUpdate);
        assert(info.isSetup && !wcscmp(info.url,L"" ROOT "download/v2.10.1/" SETUP));
        assert(calls[API]==seen+1);
        if (error==403 || error==429) {
            assert(retry>time(NULL));
            assert(checkLatest("2.10.1",&info,mock,&retry) && !info.hasUpdate && info.viaRelease);
            assert(calls[API]==seen+1);
        } else assert(!retry);
    }
    const char *bad[]={NULL,"","http://github.com" RELEASES "tag/v2.10.1",
        "https://github.com.invalid" RELEASES "tag/v2.10.1",
        "https://github.com/elsewhere/MonitorInput/releases/tag/v2.10.1",
        ROOT "tag/2.10.1",ROOT "tag/v2.10.1.1",ROOT "tag/v2.10.1-beta",
        ROOT "tag/v2.10.1?x",ROOT "tag/v2.10.1/../1",ROOT "tag/v2.10.0000000000001"};
    for (size_t i=0;i<sizeof bad/sizeof *bad;i++) {
        target=bad[i];
        assert(!checkLatest("2.4.0",&info,mock,&retry) && !info.hasUpdate);
    }
    target=RELEASES "tag/v2.10.1";
    assert(checkLatest("2.4.0",&info,mock,&retry));
    WCHAR path[MAX_PATH]=L"";
    sums=SUM "  wrong.exe\n";
    assert(!download(&info,path,MAX_PATH,mock) && !calls[PACKAGE]);
    sums=SUM "  " SETUP "\n" SUM "  " SETUP "\n";
    assert(!download(&info,path,MAX_PATH,mock) && !calls[PACKAGE]);
    sums="malformed manifest\n";
    assert(!download(&info,path,MAX_PATH,mock) && !calls[PACKAGE]);
    sums=SUM "  " SETUP "\r\n";
    for (badFile=1;badFile<=4;badFile++)
        assert(!download(&info,path,MAX_PATH,mock) && !path[0]);
    badFile=0;
    assert(download(&info,path,MAX_PATH,mock));
    assert(DeleteFileW(path));
    puts("Windows updater: primary, throttling, cooldown, fallback, strict tags and verified downloads passed.");
}

static void limited(enum Endpoint route,const WCHAR *path,Response *r) {
    if (route==API) r->status=403;
    else fetch(route,path,r);
}

int main(int argc,char **argv) {
    if (argc==1) { tests();return 0; }
    int web=!strcmp(argv[1],"--live");
    if (!web && strcmp(argv[1],"--online")) return 1;
    UpdateOnlineInfo info;
    time_t retry=0;
    if (!checkLatest("0.0.0",&info,web?limited:fetch,&retry) || !info.hasUpdate ||
        !info.isSetup || (web && !info.viaRelease)) return 2;
    printf("Latest release via %s: %s\n",info.viaRelease?"web":"API",info.tag);
    if (argc>2 && strcmp(info.tag,argv[2])) return 3;
    WCHAR dest[MAX_PATH];
    if (!Update_Download(&info,dest,MAX_PATH)) return 4;
    printf("Verified SHA-256 of Windows installer for %s. Not installed.\n",info.tag);
    return DeleteFileW(dest) ? 0 : 5;
}
