// Included by core.cpp. Stops distant buildings from flickering.
//
// The engine keeps the level's own textures in a fixed pool of tiles: 8192 x 8192 texels, 4096 tiles, even on Ultra.
// A wide view at 1440p needs more, so tiles push each other out and small parts (beams, chimneys, shutters) keep
// falling back to a coarse copy with the wrong colour. 16384 gives four times the tiles.
//
// Video memory: uncompressed (VT Compress Disabled in the game's advanced video options, part of Ultra) the large pool
// takes 3 GB. Compressed, as on High, it takes 640 MB, less than the 768 MB of the normal pool on Ultra. Cards with less
// than 12 GB get the large pool only when the textures are compressed.
//
// The engine reads the size before add-ons load, so it is set where the engine looks for it: its own settings file
// (Saved Games) and graphicsprofiles.json. It applies from the next start. The size in memory is never changed: the
// engine would then use another size than the pool it built.
#pragma once

namespace pool
{
constexpr int kLarge = 16384, kNormal = 8192;
constexpr int kUncompressedFrom = 11500; // MB of video memory
bool fix = true;
bool seen_compressed = false; // in play, with the player's own video settings loaded
int vram = -1, max_size = 0; // MB; 0 = unknown
std::wstring json_path, config_path;
std::string problem;

// ---- What the engine really built, seen when its textures are created ----
struct Texture { uint32_t size = 0; bool compressed = false; };
std::mutex mutex; std::unordered_map<uint64_t, Texture> live;
void texture_created(uint64_t handle, uint32_t w, uint32_t h, uint32_t kind) // kind: 1 RGBA8, 2 compressed, 0 other
{
	const std::lock_guard lock(mutex);
	if (kind && w == h && w >= 4096) live[handle] = { w, kind == 2 }; else live.erase(handle);
}
void texture_destroyed(uint64_t handle) { const std::lock_guard lock(mutex); live.erase(handle); }
Texture built() // the largest is the level's pool
{
	const std::lock_guard lock(mutex); Texture best;
	for (const auto &[handle, t] : live) if (t.size > best.size) best = t;
	return best;
}
int megabytes(const Texture &t) { return int(double(t.size) * t.size * (t.compressed ? 2.5 : 12.0) / 1048576.0); } // three layers

bool small_card() { return vram < kUncompressedFrom; }
// The player's own video settings can switch compression off, and the mod cannot stop that. So on a card without the
// memory for a large uncompressed pool, the pool grows only after it was seen compressed in play.
bool room() { return !small_card() || seen_compressed; }
bool wanted() { return fix && room() && (!max_size || max_size >= kLarge); }

// ---- Files ----
std::string read_file(const std::wstring &path)
{
	std::string s; FILE *f = _wfopen(path.c_str(), L"rb"); if (!f) return s;
	char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
	fclose(f); return s;
}
// Through a temporary file: a crash half way never leaves the game with half a settings file.
bool write_file(const std::wstring &path, const std::string &s)
{
	const std::wstring temporary = path + L".tobdlss-new"; FILE *f = _wfopen(temporary.c_str(), L"wb"); if (!f) return false;
	const bool ok = fwrite(s.data(), 1, s.size(), f) == s.size(); if (fclose(f) != 0 || !ok) { DeleteFileW(temporary.c_str()); return false; }
	if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
	DeleteFileW(temporary.c_str()); return false;
}
// "key" : { "level" : 123 } -> replaces the number, if everything is where it should be.
bool set_json(std::string &s, const char *key, const char *level, int value)
{
	const size_t at = s.find(std::string("\"") + key + "\""); if (at == std::string::npos) return false;
	const size_t end = s.find('}', at), name = s.find(std::string("\"") + level + "\"", at); if (end == std::string::npos || name == std::string::npos || name > end) return false;
	size_t from = s.find(':', name); if (from == std::string::npos || from > end) return false;
	++from; while (from < end && (s[from] == ' ' || s[from] == '\t')) ++from;
	size_t to = from; while (to < end && isdigit((unsigned char)s[to])) ++to;
	if (to == from) return false;
	s.replace(from, to - from, std::to_string(value)); return true;
}
// Lines of the settings file: name "value"
size_t find_line(const std::string &s, const std::string &key)
{
	for (size_t at = 0; (at = s.find(key + " \"", at)) != std::string::npos; ++at) if (at == 0 || s[at - 1] == '\n') return at;
	return std::string::npos;
}
std::string get_config(const std::string &s, const char *key)
{
	const size_t at = find_line(s, key); if (at == std::string::npos) return {};
	const size_t from = at + strlen(key) + 2, to = s.find('"', from); return to == std::string::npos ? std::string() : s.substr(from, to - from);
}
void set_config(std::string &s, const char *key, const std::string &value) // empty: removes the line
{
	const size_t at = find_line(s, key); const std::string line = std::string(key) + " \"" + value + "\"";
	const std::string newline = s.find("\r\n") != std::string::npos ? "\r\n" : "\n";
	if (at == std::string::npos) { if (!value.empty()) { if (!s.empty() && s.back() != '\n') s += newline; s += line + newline; } return; }
	size_t end = s.find('\n', at); if (value.empty()) { s.erase(at, end == std::string::npos ? std::string::npos : end + 1 - at); return; }
	if (end == std::string::npos) end = s.size(); if (end > at && s[end - 1] == '\r') --end;
	s.replace(at, end - at, line);
}

void find_paths()
{
	if (!json_path.empty()) return;
	json_path = std::wstring(g_host->dir) + L"\\base\\graphicsprofiles.json";
	const GUID saved_games = { 0x4C5C32FF, 0xBB9D, 0x43b0, { 0xB5, 0xB4, 0x2D, 0x72, 0xE5, 0x4E, 0xAA, 0xA4 } };
	PWSTR folder = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(saved_games, 0, nullptr, &folder)) && folder) config_path = std::wstring(folder) + L"\\MachineGames\\Wolfenstein The Old Blood\\base\\wolftobConfig.cfg";
	CoTaskMemFree(folder);
}

// Brings both files in line with the settings. Does nothing when they already are.
void write_settings()
{
	find_paths(); problem.clear();
	const std::wstring backup = json_path + L".tobdlss-backup";
	std::string text = read_file(json_path);
	if (!text.empty())
	{
		std::string next = text;
		if (fix)
		{
			bool ok = true;
			for (const char *level : { "mid", "high", "ultra" }) ok &= set_json(next, "vt_pageImageSizeUnique", level, wanted() ? kLarge : kNormal);
			ok &= set_json(next, "vt_uncompressedPhysicalImages", "ultra", small_card() ? 0 : 1);
			if (!ok) { next = text; log("texture pool: graphicsprofiles.json looks different, left alone"); }
			else if (next != text && GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES && !write_file(backup, text)) { next = text; problem = "cannot write to the game folder"; }
		}
		else { const std::string original = read_file(backup); if (!original.empty()) next = original; }
		if (next != text) { if (write_file(json_path, next)) log("texture pool: graphicsprofiles.json updated"); else problem = "cannot write to the game folder"; }
	}
	text = config_path.empty() ? std::string() : read_file(config_path);
	if (!text.empty())
	{
		std::string next = text; const char *size = "vt_pageImageSizeUnique", *plain = "vt_uncompressedPhysicalImages";
		const bool ours = read_int(L"PoolWritten", 0) != 0;
		if (fix)
		{
			if (!ours) { const std::string old = get_config(text, plain); write_int(L"PoolOldUncompressed", old.empty() ? -1 : atoi(old.c_str())); write_int(L"PoolWritten", 1); }
			set_config(next, size, std::to_string(wanted() ? kLarge : kNormal));
			const int old = read_int(L"PoolOldUncompressed", -1);
			set_config(next, plain, small_card() ? "0" : old < 0 ? std::string() : std::to_string(old));
		}
		else if (ours)
		{
			const int old = read_int(L"PoolOldUncompressed", -1);
			set_config(next, size, std::to_string(kNormal)); set_config(next, plain, old < 0 ? std::string() : std::to_string(old));
			// While the large pool is still in use, the game can write its size back (it does when a video option changes).
			if (const Texture now = built(); now.size && now.size < kLarge) write_int(L"PoolWritten", 0);
		}
		if (next != text) { if (write_file(config_path, next)) log("texture pool: the game's settings file updated"); else problem = "cannot write to the game's settings"; }
	}
	else log("texture pool: the game's settings file was not found");
	if (!problem.empty()) log("texture pool: %s", problem.c_str());
}

uint64_t config_stamp()
{
	WIN32_FILE_ATTRIBUTE_DATA a{}; if (config_path.empty() || !GetFileAttributesExW(config_path.c_str(), GetFileExInfoStandard, &a)) return 0;
	return uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32 | a.ftLastWriteTime.dwLowDateTime;
}

// Once per frame. playing: the camera and the grade pass were seen, so the game's profile is loaded.
void frame(uint64_t number, bool playing)
{
	static uint64_t stamp = 0; static unsigned played = 0; static Texture told;
	if (vram < 0)
	{
		const char *vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR)); GLint kb = 0;
		if (vendor && strstr(vendor, "NVIDIA")) glGetIntegerv(0x9047 /* GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &kb);
		vram = kb / 1024; glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
		log("texture pool: fix %s, %d MB video memory, largest texture %d", fix ? "on" : "off", vram, max_size);
	}
	const Texture now = built();
	if (now.size != told.size || now.compressed != told.compressed) { told = now; log("texture pool: the game built %u, %s, about %d MB", now.size, now.compressed ? "compressed" : "uncompressed", megabytes(now)); }
	if (playing) ++played;
	if (playing && played % 300 == 0 && now.size && now.compressed != seen_compressed)
	{
		seen_compressed = now.compressed; write_int(L"SeenCompressed", seen_compressed);
		log("texture pool: %s in play%s", now.compressed ? "compressed" : "uncompressed", wanted() || !fix ? "" : ", so the size stays normal on this card"); write_settings();
	}
	// The game rewrites its settings file now and then.
	if (number == 120 || (number > 120 && number % 600 == 0)) { find_paths(); const uint64_t at = config_stamp(); if (at != stamp || number == 120) { write_settings(); stamp = config_stamp(); } }
}

void menu(bool &changed)
{
	const Texture now = built(); bool files = false;
	if (ImGui::Checkbox("Fix flickering building textures", &fix)) files = true;
	if (ImGui::IsItemHovered()) ImGui::SetTooltip("Gives the game four times the room for the level's textures, so parts of distant\nbuildings stop changing colour. Applies the next time the game starts.");
	if (now.size) ImGui::Text("Building textures: %s size, %s, %d MB", now.size >= kLarge ? "large" : "normal", now.compressed ? "compressed" : "uncompressed", megabytes(now));
	if (now.size && wanted() != (now.size >= kLarge)) ImGui::TextUnformatted("Restart the game to apply the change.");
	else if (fix && now.size && !now.compressed) ImGui::TextWrapped(now.size >= kLarge
		? "To use 640 MB instead, set VT Compress to Enabled in the game's advanced video options."
		: "To use the fix on this card, set VT Compress to Enabled in the game's advanced video options, play for a moment, then restart the game.");
	if (!problem.empty()) ImGui::TextWrapped("Could not save the change: %s. The Steam launch option +vt_pageImageSizeUnique 16384 does the same.", problem.c_str());
	if (files) { write_settings(); changed = true; }
}
}
