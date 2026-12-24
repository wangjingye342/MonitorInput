// Only the harness binds to an ephemeral loopback port. Keep the allocation
// and the release in the same C runtime, including when Python uses UCRT.
static unsigned short test_port;
#define MI_CLIP_TEST_PORT test_port
#define MI_CLIP_CONFIRM_MS 1500
#include "../shared/clipboard.c"

void test_listen(unsigned short port) { test_port=port; }
void *test_copy(const void *source,size_t n) {
    void *p=malloc(n);
    if (p) memcpy(p,source,n);
    return p;
}
