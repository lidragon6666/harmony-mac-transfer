#ifndef HM_BRIDGE_H
#define HM_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HmSession HmSession;

/* 1 if an MTP device is currently plugged in, 0 otherwise. Cheap; for polling. */
int hm_detect(void);

HmSession* hm_connect(char** errorOut);
void hm_disconnect(HmSession* session);

char* hm_device_info_json(HmSession* session, char** errorOut);
char* hm_list_json(HmSession* session, const char* path, char** errorOut);

int hm_download(
    HmSession* session,
    const char* remotePath,
    const char* localPath,
    void (*progress)(void* ctx, unsigned long long done, unsigned long long total),
    void* ctx,
    char** errorOut
);

int hm_upload(
    HmSession* session,
    const char* localPath,
    const char* remoteDirPath,
    void (*progress)(void* ctx, unsigned long long done, unsigned long long total),
    void* ctx,
    char** errorOut
);

int hm_mkdir(HmSession* session, const char* remotePath, char** errorOut);
int hm_delete(HmSession* session, const char* remotePath, char** errorOut);

void hm_free_string(char* value);

#ifdef __cplusplus
}
#endif

#endif
