#pragma once

#include <cstdint>

struct SndBank;
struct snd_alias_list_t;

namespace bo1 {
class IwdTextureStore;
struct RgbaTexture;
}

namespace bo1::audio {

// Inicializa el stream AAudio de baja latencia (48 kHz estero float32)
bool InitAudioEngine();

// Detiene y libera el stream AAudio
void ShutdownAudioEngine();

// Pausa / reanuda audio (por ejemplo al salir al menu o pausar la app)
void SetAudioMuted(bool muted);

// Limpia el indice de SndBanks al descargar un mapa
void ClearSoundBanks();

// Registra todos los alias de un SndBank deserializado de FastFile
void RegisterSoundBank(const SndBank* bank);

// Entrega el indice .iwd del mapa cargado para leer sonidos streamed (.wav)
void SetAudioIwdStore(bo1::IwdTextureStore&& store);

// Decodifica una textura .iwi real del .iwd montado (ej: overlay_low_health, menu_zom_lobby_blood_big01)
bool DecodeMountedIwiTexture(const char* imageName, bo1::RgbaTexture& outTex, uint32_t maxDim = 512);

// Imprime estadisticas de alias y formatos cargados (PCMS16, MSADPCM, streamed)
void LogSoundBankStats();

// Busca un alias por nombre o por ID hash (usado por SND_FindAlias y eventos EV_SOUND_ALIAS)
snd_alias_list_t* FindSoundAliasByName(const char* name);
snd_alias_list_t* FindSoundAliasById(unsigned int id);

// Actualiza posicion y orientacion del oyente (camara del jugador) para paneo 3D y atenuacion
void UpdateListener(const float pos[3], const float yawDeg);

// Reproduce un alias 2D (armas en 1a persona, musica, locutor, HUD)
void PlayLocalShot(const char* aliasName, float volumeScale);
void PlayAlias2D(const char* aliasName, float volumeScale = 1.0f);
void PlayAliasId2D(unsigned int aliasId, float volumeScale = 1.0f);

// Reproduce un alias 3D en una posicion del mundo (zombies, barreras, puertas, explosiones)
void PlayAlias3D(const char* aliasName, const float worldPos[3], float volumeScale = 1.0f);
void PlayAliasId3D(unsigned int aliasId, const float worldPos[3], float volumeScale = 1.0f);

// Sonidos en bucle asociados a una entidad (ambiente, maquinas perk, fuego)
void PlayLoopAliasId3D(int entNum, unsigned int aliasId, const float* worldPos, float volumeScale = 0.7f);
void StopLoopByEntity(int entNum);

// Musica de fondo / estados de ronda (detiene la pista anterior y reproduce la nueva)
void PlayMusicAlias(const char* aliasName, float volumeScale = 0.55f);
void StopMusic();

// Busca el primer alias cargado cuyo nombre contenga el prefijo dado (fallback para pasos/impactos)
const char* FindFirstAliasWithPrefix(const char* prefix);

} // namespace bo1::audio
