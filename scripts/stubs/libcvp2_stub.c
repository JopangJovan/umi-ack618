typedef unsigned int u32;
typedef unsigned long u64;
typedef int s32;

extern int synx_signal(int synx_obj, int status);

struct cvp_fence {
    s32 synx_obj;
    u32 secure_key;
};

static int dummy_session = 1;
static int dummy_dme = 2;

void *cvpCreateSession(void *cb, void *user) { (void)cb; (void)user; return &dummy_session; }
int cvpDeleteSession(void *s) { (void)s; return 0; }
int cvpStartSession(void *s) { (void)s; return 0; }
int cvpStopSession(void *s) { (void)s; return 0; }

void *cvpInitDme(void *s, void *cfg, void *req, void *cb, void *user) {
    (void)s; (void)cfg; (void)cb; (void)user;
    if (req) {
        u32 *r = (u32 *)req;
        for (int i = 0; i < 8; i++) r[i] = 4096;
    }
    return &dummy_dme;
}

int cvpDeInitDme(void *h) { (void)h; return 0; }

int cvpDme_Async(void *h, void *a1, void *a2, void *a3, void *a4, void *a5,
                 void *a6, void *a7, void *a8, void *a9,
                 const struct cvp_fence *fences, u32 num_fences, void *a12) {
    (void)h; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    (void)a6; (void)a7; (void)a8; (void)a9; (void)a12;
    if (fences && num_fences <= 16) {
        /* fence[0] is IFE0 input fence; fences[1..] are CVP0 output fences to IPE0 */
        for (u32 i = 1; i < num_fences; i++) {
            if (fences[i].synx_obj > 0) {
                synx_signal(fences[i].synx_obj, 2);
            }
        }
    }
    return 0;
}

int cvpQueryImageInfo_dme(void *a0, void *a1, void *a2) { (void)a0; (void)a1; (void)a2; return 0; }
int cvpQueryImageInfo(void *a0, void *a1, void *a2) { (void)a0; (void)a1; (void)a2; return 0; }
