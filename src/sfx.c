#include <stdint.h>

#include <patch.h>
#include <log.h>
#include <util/sb.h>
#include <math.h>
#include <sfx.h>

// extremely complex patch to manage looping sounds created by vehicles:
// the game's original behavior meant only one vehicle could have working sound.
// if there were multiple vehicle, each vehicle would modify the same sound's 
// position, constantly toggling its playing state while moving its source back
// to the same position over and over, causing a single vehicle to repeat the 
// first 1/30th of a second over and over.
//
// our approach is to give each emitter of the same sound a unique ID, and only
// move the sound's position to the closest emitter of that sound, skipping any
// movement that could stop the sound from playing

struct SoundRef {
	uint32_t id;
	uint32_t count;
	int32_t active_emitter;
	uint32_t sound_handle;
};

struct SoundEmitterRef {
	uint32_t id;
	uint32_t sound;
	uint32_t dist;
};

struct CVector {
	int32_t x;
	int32_t y;
	int32_t z;
};

struct stretchyBuffer *car_sounds = NULL;
struct stretchyBuffer *car_sound_emitters = NULL;

uint32_t currentEmitterSerial;

uint32_t getSoundDist(struct CVector *pos) {
	int32_t (__cdecl *Utils_CrapDist)(struct CVector *, struct CVector *) = 0x004c6880;

	// get camera position
	uint32_t current_camera = *((uint32_t *)0x0055c69c);
	struct CVector *camera_pos = 0x0055c42c + (current_camera * 0x29);

	struct CVector tmp = *camera_pos;
	tmp.x <<= 0xc;
	tmp.y <<= 0xc;
	tmp.z <<= 0xc;

	return Utils_CrapDist(pos, &tmp);
}

uint32_t SFX_PlayPos_Wrapper(uint32_t sound_id, struct CVector *pos, uint32_t pitch_offset) {
	uint32_t (__cdecl *SFX_PlayPos)(uint32_t, struct CVector *, uint32_t) = 0x004ab0b0;

	// create lists if they don't exist yet
	if (!car_sounds) {
		car_sounds = sb_alloc(sizeof(struct SoundRef), 4);
	}

	if (!car_sound_emitters) {
		car_sound_emitters = sb_alloc(sizeof(struct SoundEmitterRef), 8);
	}

	// find sound id
	int32_t found_sound = -1;
	for (int i = 0; i < car_sounds->count; i++) {
		struct SoundRef *sound = ((struct SoundRef *)car_sounds->data) + i;
		if (sound->id == sound_id) {
			found_sound = i;
			break;
		}
	}

	// if not found, create a new entry
	if (found_sound == -1) {
		// create the sound
		uint32_t sound_handle = SFX_PlayPos(sound_id, pos, pitch_offset);

		struct SoundRef newref = {
			.id = sound_id,
			.count = 0,
			.active_emitter = -1,
			.sound_handle = sound_handle,
		};

		found_sound = car_sounds->count;
		sb_push_back(car_sounds, &newref);
	}

	struct SoundRef *p_found_sound = ((struct SoundRef *)car_sounds->data) + found_sound;

	// create entry for our new emitter
	struct SoundEmitterRef newemitter = {
		.id = currentEmitterSerial,
		.sound = found_sound,
		.dist = getSoundDist(pos),
	};

	currentEmitterSerial++;
	if (currentEmitterSerial & 0x80000000) {
		currentEmitterSerial = 0;	// don't let the serial number get to negatives to avoid the incredibly unlikely case it becomes -1
	}

	uint32_t emitter_idx = car_sound_emitters->count;
	sb_push_back(car_sound_emitters, &newemitter);

	// if this is the only emitter, set it as active
	if (p_found_sound->count == 0) {
		p_found_sound->active_emitter = emitter_idx;
	}
	else {
		// set this as active emitter if it's closer than current active
		struct SoundEmitterRef *current_active = ((struct SoundEmitterRef *)car_sound_emitters->data) + p_found_sound->active_emitter;
		if (current_active->dist > newemitter.dist) {
			p_found_sound->active_emitter = emitter_idx;
		}
	}

	p_found_sound->count++;

	return newemitter.id;
}

void __cdecl SFX_ModifyPos_Wrapper(uint32_t id, struct CVector *pos, uint32_t delta_dist) {
	uint32_t (__cdecl *SFX_ModifyPos)(uint32_t, struct CVector *, uint32_t) = 0x004ab190;

	// get emitter ref
	uint32_t self_idx = 0;
	struct SoundEmitterRef *p_emitter = NULL;
	for (int i = 0; i < car_sound_emitters->count; i++) {
		struct SoundEmitterRef *emitter = ((struct SoundEmitterRef *)car_sound_emitters->data) + i;
		if (emitter->id == id) {
			self_idx = i;
			p_emitter = emitter;
			break;
		}
	}

	if (!p_emitter) {
		return;
	}

	struct SoundRef *p_sound = ((struct SoundRef *)car_sounds->data) + p_emitter->sound;

	// update distance
	p_emitter->dist = getSoundDist(pos);

	// if this sound is not active but now closer, make it active
	if (p_sound->active_emitter != self_idx) {
		struct SoundEmitterRef *active_emitter = ((struct SoundEmitterRef *)car_sound_emitters->data) + p_sound->active_emitter;
		if (active_emitter->dist > p_emitter->dist) {
			p_sound->active_emitter = self_idx;
		}
	}

	if (p_sound->active_emitter == self_idx) {
		SFX_ModifyPos(p_sound->sound_handle, pos, delta_dist);
	}
}

void __fastcall BaddyDeleteWrapper(int self) {
	void (__fastcall *BaddyDeleteWrapper)(int) = 0x004128c0;

	// find our sound, if it exists
	uint32_t emitter_id = *(uint32_t *)(self + 0x1d0);

	if (emitter_id != -1) {
		*(uint32_t *)(self + 0x1d0) = -1;	// make our sound handle invalid so it doesn't delete a sound used by another emitter

		// find sound in list
		uint32_t self_idx = 0;
		struct SoundEmitterRef *p_emitter = NULL;
		for (int i = 0; i < car_sound_emitters->count; i++) {
			struct SoundEmitterRef *emitter = ((struct SoundEmitterRef *)car_sound_emitters->data) + i;
			if (emitter->id == emitter_id) {
				self_idx = i;
				p_emitter = emitter;
				break;
			}
		}

		// if any active sounds have a higher index, decrement those to account for deletion
		for (int i = 0; i < car_sounds->count; i++) {
			struct SoundRef *sound = ((struct SoundRef *)car_sounds->data) + i;
			if (sound->active_emitter > self_idx) {
				sound->active_emitter--;
			}
		}

		// before deletion, get sound index
		uint32_t self_sound_idx = p_emitter->sound;
		struct SoundRef *p_self_sound = ((struct SoundRef *)car_sounds->data) + self_sound_idx;
		uint32_t self_sound_id = p_self_sound->id;

		// shift other emitters, deleting ourself
		memmove(((struct SoundEmitterRef *)car_sound_emitters->data) + self_idx, ((struct SoundEmitterRef *)car_sound_emitters->data) + self_idx + 1, car_sound_emitters->count - self_idx);
		car_sound_emitters->count--;

		// now decrement the sound's count and delete if needed
		p_self_sound->count--;

		if (p_self_sound->count == 0) {
			// this is the last emitter, forward the sound's handle to the object to be deleted
			*(uint32_t*)(self + 0x1d0) = p_self_sound->sound_handle;

			// if any active sounds refer to a higher sound index, decrement those to account for deletion
			for (int i = 0; i < car_sound_emitters->count; i++) {
				struct SoundEmitterRef *emitter = ((struct SoundEmitterRef *)car_sound_emitters->data) + i;
				if (emitter->sound > self_sound_idx) {
					emitter->sound--;
				}
			}

			// shift other sounds, deleting our sound
			memmove(((struct SoundRef *)car_sounds->data) + self_sound_idx, ((struct SoundRef *)car_sounds->data) + self_sound_idx + 1, car_sounds->count - self_sound_idx);
			car_sounds->count--;
		}
	}

	BaddyDeleteWrapper(self);
}

void SFX_ModifyVol_Wrapper(uint32_t id, uint32_t l, uint32_t r) {
	void (__cdecl *SFX_ModifyVol)(uint32_t, uint32_t, uint32_t) = 0x004ab230;

	// get emitter ref
	uint32_t self_idx = 0;
	struct SoundEmitterRef *p_emitter = NULL;
	for (int i = 0; i < car_sound_emitters->count; i++) {
		struct SoundEmitterRef *emitter = ((struct SoundEmitterRef *)car_sound_emitters->data) + i;
		if (emitter->id == id) {
			self_idx = i;
			p_emitter = emitter;
			break;
		}
	}

	if (!p_emitter) {
		log_printf(LL_ERROR, "FAILED TO FIND SOUND EMITTER 0x%08x\n", id);
		return;
	}

	struct SoundRef *p_sound = ((struct SoundRef *)car_sounds->data) + p_emitter->sound;

	SFX_ModifyVol(p_sound->sound_handle, l, r);
}

int32_t fixed_cos(int32_t in) {
	float in_float = ((float)in / 4095.0f);
	in_float = cosf(in_float);
	return (int32_t)(in_float * 4095.0f);
}

int32_t fixed_atan2(int32_t a, int32_t b) {
	//int32_t (__cdecl *orig_ratan2)(int32_t, int32_t) = 0x004e5730;

	//log_printf(LL_DEBUG, "ATAN2: %d, %d\n", a, b);

	float a_float = ((float)a / 4095.0f);
	float b_float = ((float)b / 4095.0f);

	float result = atan2f(a, b);



result /= 3.14159f;	// into 180 degree halves
result *= 2048.0f;	// same as above but fixed point
while (result < 0) {
	result += 4096.0f;
}

//log_printf(LL_DEBUG, "ATAN2: %d, %d = %f (%d vs %d)\n", a, b, result, (int32_t)result, orig_ratan2(a, b));

return result;
}

int32_t CalcSpationAttenuationWrapper(void* pos, int32_t near, int32_t far) {
	int32_t(__cdecl * orig_attenuation)(void*, int32_t, int32_t) = 0x004c78f0;

	int32_t result = orig_attenuation(pos, near, far);

	//log_printf(LL_DEBUG, "ATTENUATION RESULT: 0x%08x\n", result);

	return result;
}

void set_sound_vol_wrapper(void* sound, int32_t left, int32_t right) {
	void(__cdecl * orig_func)(void*, int32_t, int32_t) = 0x004f05a0;

	//log_printf(LL_DEBUG, "SOUND VOL INPUT: 0x%08x, 0x%08x\n", left, right);

	orig_func(sound, left, right);
}

int32_t get_pan_value(int32_t left, int32_t right) {
	log_printf(LL_DEBUG, "GETTING PAN VALUE: 0x%08x 0x%08x\n", left, right);

	float scale = 1.0f;
	if (left > right) {
		scale = (float)left;
	}
	else {
		scale = (float)right;
	}

	float left_scaled = (float)left / scale;
	float right_scaled = (float)right / scale;

	float pan = right_scaled - left_scaled;

	return (uint32_t)(pan * 10000.0f);
}

int32_t get_volume_value_print(float sound_vol, int32_t vol) {
	int32_t* SFXLEVEL = 0x00528ca4;

	float sfx_vol = (float)*SFXLEVEL / (float)0x4000;

	log_printf(LL_DEBUG, "SOUND VOLUME: %f, VOLUME SETTING: %f\n", sound_vol, sfx_vol);

	float base_vol = (float)vol / 16384.0f;

	float vol_pct = (float)base_vol * sound_vol;

	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	log_printf(LL_DEBUG, "SOUND OUTPUT VOL: %f\n", vol_pct);

	vol_pct *= sfx_vol;

	log_printf(LL_DEBUG, "SOUND OUTPUT VOL AFTER SETTING: %f\n", vol_pct);
	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	if (vol_pct > 0.0001f) {
		float output_vol = 2500.0 * log10f(vol_pct * 10000.0f);
		return (uint32_t)(output_vol - 10000.0f);
	}
	else {
		return -10000;
	}
}

int32_t get_volume_value_start(float sound_vol, int32_t vol) {
	int32_t* SFXLEVEL = 0x00528ca4;

	float sfx_vol = (float)*SFXLEVEL / (float)0x4000;

	log_printf(LL_DEBUG, "SOUND VOLUME: %f, VOLUME SETTING: %f\n", sound_vol, sfx_vol);

	float base_vol = (float)vol / 16384.0f;

	float vol_pct = (float)base_vol * sound_vol;

	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	log_printf(LL_DEBUG, "SOUND OUTPUT VOL: %f\n", vol_pct);

	vol_pct *= sfx_vol;

	log_printf(LL_DEBUG, "SOUND OUTPUT VOL AFTER SETTING: %f\n", vol_pct);
	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	if (vol_pct > 0.0001f) {
		float output_vol = 2500.0 * log10f(vol_pct * 10000.0f);
		return (uint32_t)(output_vol - 10000.0f);
		//return 0;
	}
	else {
		return -10000;
		//return 0;
	}
}

int32_t get_volume_value(float sound_vol, int32_t vol) {
	int32_t* SFXLEVEL = 0x00528ca4;

	float sfx_vol = (float)*SFXLEVEL / (float)0x4000;

	//log_printf(LL_DEBUG, "SOUND VOLUME: %f, VOLUME SETTING: %f\n", sound_vol, sfx_vol);

	float base_vol = (float)vol / 16384.0f;

	float vol_pct = (float)base_vol * sound_vol;

	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	//log_printf(LL_DEBUG, "SOUND OUTPUT VOL: %f\n", vol_pct);

	vol_pct *= sfx_vol;

	//log_printf(LL_DEBUG, "SOUND OUTPUT VOL AFTER SETTING: %f\n", vol_pct);
	if (vol_pct > 1.0f) {
		vol_pct = 1.0f;
	}

	if (vol_pct > 0.0001f) {
		float output_vol = 2500.0 * log10f(vol_pct * 10000.0f);
		return (uint32_t)(output_vol - 10000.0f);
	}
	else {
		return -10000;
	}
}

int32_t get_volume_value_sound_idx(int32_t sound_idx, int32_t vol) {
	//log_printf(LL_DEBUG, "GETTING VOLUME VALUE (IDX): 0x%08x 0x%08x\n", sound_idx, vol);

	float** SoundTable = (float*)0x029d4970;

	float sound_vol = *((*(SoundTable + sound_idx)) + 1);

	return get_volume_value(sound_vol, vol);
}

int32_t get_volume_value_pos_print(float* sound, int32_t vol) {
	log_printf(LL_DEBUG, "GETTING VOLUME VALUE (POS): 0x%08x 0x%08x\n", sound, vol);

	float sound_vol = *(sound + 1);

	return get_volume_value_print(sound_vol, vol);
}

int32_t get_volume_value_pos_start(float* sound, int32_t vol) {
	log_printf(LL_DEBUG, "GETTING VOLUME VALUE (POS): 0x%08x 0x%08x\n", sound, vol);

	float sound_vol = *(sound + 1);

	return get_volume_value_start(sound_vol, vol);
}

int32_t get_volume_value_pos(float* sound, int32_t vol) {
	//log_printf(LL_DEBUG, "GETTING VOLUME VALUE (POS): 0x%08x 0x%08x\n", sound, vol);

	float sound_vol = *(sound + 1);

	return get_volume_value(sound_vol, vol);
}

void *SOUNDLIB_Play_vol_wrapper(void* sound, int32_t left, int32_t right, int32_t pitch) {
	// wrapper that clamps a sound's volume to 1.0 before applying the volume setting
	void *(__cdecl *orig_func)(void *, int32_t, int32_t, int32_t) = 0x004eff10;

	int32_t *SFXLEVEL = 0x00528ca4;

	float vol = (float)*SFXLEVEL / (float)0x4000;

	//left = 0xb29;
	//right = 0xb29;

	int32_t *SFX = 0x00568b38;

	log_printf(LL_DEBUG, "PLAYING SOUND 0x%08x: 0x%08x, 0x%08x, pitch 0x%08x VOL IS %d (%f) SFX = %d\n", sound, left, right, pitch, *SFXLEVEL, vol, *SFX);

	return orig_func(sound, left, right, pitch);
}

void fixVabVolume(uint32_t bank) {
	// set any volume > 1.0 to 1.0
	struct vab_bank* vab_lookup = (struct vab_bank*)0x00549730;
	struct vab_bank* vab_bank = vab_lookup + bank;

	struct vab_entry* entry = vab_bank->sounds;
	while (entry->index != -1) {
		if (entry->vol > 1.0f) {
			log_printf(LL_DEBUG, "FOUND ENTRY %s WITH VOL %f!\n", entry->name, entry->vol);

			entry->vol = 2.0f;
		}

		entry++;
	}

	void* (__cdecl * orig_func)(int32_t) = 0x004efa50;
	orig_func(bank);
}

void patchVabLimiter() {
	patchCall(0x004aaa34, fixVabVolume);
	patchCall(0x004aae6d, fixVabVolume);
}


void patchSoundVol() {
	
	// SFX_PlayX - remove SFXLEVEL
	patchNop(0x004aafda, 10);
	//patchCall(0x004ab00e, SOUNDLIB_Play_vol_wrapper);
	//patchNop(0x004ab002, 5);

	// SFX_PlayPos - remove SFXLEVEL
	patchNop(0x004ab0f2, 6);
	patchNop(0x004ab0fb, 6);

	// SFX_PlayLR - remove SFXLEVEL
	patchNop(0x004ab042, 6);
	patchNop(0x004ab04c, 6);

	//SFX_ModifyVol - remove SFXLEVEL
	patchNop(0x004ab264, 12);
	// PUSH EDI -> PUSH ECX
	patchByte(0x004ab270, 0x51);
	// PUSH EAX -> PUSH EDX
	patchByte(0x004ab271, 0x52);

	//SFX_ModifyPos - remove SFXLEVEL
	patchNop(0x004ab1e2, 3);
	// MOV ECX,ESI
	patchByte(0x004ab1e2 + 0, 0x89);
	patchByte(0x004ab1e2 + 1, 0xd1);
	patchNop(0x004ab1ed, 3);
	patchNop(0x004ab20a, 6);
	// MOV ESI,EAX
	patchByte(0x004ab20a + 0, 0x89);
	patchByte(0x004ab20a + 1, 0xc6);
	
	// fix volume in SOUNDLIB_Play
	// clear volume calculations
	patchNop(0x004f00c1, 41);
	patchNop(0x004f00ed, 4);
	patchNop(0x004f00fd, 10);
	// replace FILD with MOV EAX
	patchByte(0x004f00bd, 0x8b);
	// PUSH EAX
	patchByte(0x004f00c1 + 0, 0x67);
	patchByte(0x004f00c1 + 1, 0x50);
	// PUSH ECX
	patchByte(0x004f00c1 + 2, 0x67);
	patchByte(0x004f00c1 + 3, 0x51);
	// we have the sound and input volume, get output volume
	patchCall(0x004f00c1 + 4, get_volume_value_sound_idx);
	// ADD ESP,0x8
	patchByte(0x004f00c1 + 9, 0x83);
	patchByte(0x004f00c1 + 10, 0xc4);
	patchByte(0x004f00c1 + 11, 0x08);
	// MOV dword ptr [ESP+0x10],EAX
	patchByte(0x004f00c1 + 12, 0x89);
	patchByte(0x004f00c1 + 13, 0x44);
	patchByte(0x004f00c1 + 14, 0x24);
	patchByte(0x004f00c1 + 15, 0x10);
	// MOV EAX,dword ptr [ESP+0x10]
	patchByte(0x004f00fd + 0, 0x8b);
	patchByte(0x004f00fd + 1, 0x44);
	patchByte(0x004f00fd + 2, 0x24);
	patchByte(0x004f00fd + 3, 0x10);
	
	
	// fix volume in (other) SOUNDLIB_Play
	// clear volume calculations
	patchNop(0x004f0384, 33);
	patchNop(0x004f03a9, 4);
	patchNop(0x004f03bd, 10);
	// replace FILD with MOV EAX
	patchByte(0x004f0380, 0x8b);
	// PUSH EAX
	patchByte(0x004f0384 + 0, 0x50);
	// PUSH ECX
	patchByte(0x004f0384 + 1, 0x51);
	// we have the sound and input volume, get output volume
	patchCall(0x004f0384 + 4, get_volume_value_pos_start);
	// ADD ESP,0x8
	patchByte(0x004f0384 + 9, 0x83);
	patchByte(0x004f0384 + 10, 0xc4);
	patchByte(0x004f0384 + 11, 0x08);
	// MOV dword ptr [ESP+0x24],EAX
	patchByte(0x004f0384 + 13, 0x89);
	patchByte(0x004f0384 + 14, 0x44);
	patchByte(0x004f0384 + 15, 0x24);
	patchByte(0x004f0384 + 16, 0x24);
	// MOV EAX,dword ptr [ESP+0x24]
	patchByte(0x004f03bd + 0, 0x8b);
	patchByte(0x004f03bd + 1, 0x44);
	patchByte(0x004f03bd + 2, 0x24);
	patchByte(0x004f03bd + 3, 0x24);
	
	
	// fix volume in SOUNDLIB_SetVolume
	patchNop(0x004f0639, 34);
	patchNop(0x004f065e, 4);
	patchNop(0x004f0672, 10);
	// replace FILD with MOV EAX
	patchByte(0x004f0631, 0x8b);
	// PUSH ECX (not used by us, but it was getting clobbered)
	patchByte(0x004f0639 + 0, 0x51);
	// PUSH EAX
	patchByte(0x004f0639 + 1, 0x50);
	// PUSH EDX
	patchByte(0x004f0639 + 3, 0x52);
	// we have the sound and input volume, get output volume
	patchCall(0x004f0639 + 4, get_volume_value_pos_print);
	// ADD ESP,0x8
	patchByte(0x004f0639 + 9, 0x83);
	patchByte(0x004f0639 + 10, 0xc4);
	patchByte(0x004f0639 + 11, 0x08);
	// POP ECX
	patchByte(0x004f0639 + 12, 0x59);
	// MOV dword ptr [ESP+0x18],EAX
	patchByte(0x004f0639 + 13, 0x89);
	patchByte(0x004f0639 + 14, 0x44);
	patchByte(0x004f0639 + 15, 0x24);
	patchByte(0x004f0639 + 16, 0x18);
	// MOV EAX,dword ptr [ESP+0x18]
	patchByte(0x004f0672 + 0, 0x8b);
	patchByte(0x004f0672 + 1, 0x44);
	patchByte(0x004f0672 + 2, 0x24);
	patchByte(0x004f0672 + 3, 0x18);

	
	//patchNop(0x004f04ef, 5);
	//patchNop(0x004f023c, 5);
	//patchNop(0x004f0364, 5);
	//patchByte(0x004f0351, 0xeb);


	// 004f00bd = sound vol.
}

void patchPositionalSFX() {
	// replace pan value logic with corrected logic in SOUNDLIB_SetVolume
	patchNop(0x004f0711, 50);
	// PUSH EAX
	patchByte(0x004f0711 + 0, 0x67);
	patchByte(0x004f0711 + 1, 0x50);
	// PUSH ECX
	patchByte(0x004f0711 + 2, 0x67);
	patchByte(0x004f0711 + 3, 0x51);
	// call function that returns the correct value
	// we expected the value in EAX so we don't need to worry about moving it
	patchCall(0x004f0711 + 4, get_pan_value);
	// ADD ECX,0x8
	patchByte(0x004f0711 + 9, 0x83);
	patchByte(0x004f0711 + 10, 0xc4);
	patchByte(0x004f0711 + 11, 0x08);

	// replace pan value logic with corrected logic in SOUNDLIB_Play
	patchNop(0x004f01af, 50);
	// PUSH EAX
	patchByte(0x004f01af + 0, 0x67);
	patchByte(0x004f01af + 1, 0x50);
	// PUSH ECX
	patchByte(0x004f01af + 2, 0x67);
	patchByte(0x004f01af + 3, 0x51);
	// call function that returns the correct value
	// we expected the value in EAX so we don't need to worry about moving it
	patchCall(0x004f01af + 4, get_pan_value);
	// ADD ESP,0x8
	patchByte(0x004f01af + 9, 0x83);
	patchByte(0x004f01af + 10, 0xc4);
	patchByte(0x004f01af + 11, 0x08);
}

void patchCarSFX() {
	patchCall(0x0041276a, SFX_PlayPos_Wrapper);
	patchCall(0x004129c3, SFX_ModifyPos_Wrapper);
	patchCall(0x004128a3, BaddyDeleteWrapper);
	patchCall(0x00412789, SFX_ModifyVol_Wrapper);
}

void installSfxPatches() {
	patchCarSFX();
	patchPositionalSFX();
	//patchVabLimiter();
	patchSoundVol();
}
