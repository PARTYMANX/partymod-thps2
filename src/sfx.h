#ifndef _SFX_H_
#define _SFX_H_

struct vab_entry {
    int32_t index;
    float vol;
    uint32_t tuning;
    char name[32];
    uint32_t loop;
    int32_t unk4;  // always -1?
};

struct vab_bank {
    struct vab_entry sounds[66];
};

void installSfxPatches();

#endif