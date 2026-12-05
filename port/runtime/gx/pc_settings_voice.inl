// Settings, Audio page: proximity voice chat (host/voice.h). The launcher's Settings button opens this same
// panel, so the microphone is picked, tested and tuned there before a match. Included by pc_settings.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later

// The signal meter: the microphone's level after gain on a -60..0 dB scale, the threshold as a line on it.
// Green while open mic would send, grey under the threshold.
static void voice_meter(float level, int threshold, bool open_mic) {
  const float width = ImGui::CalcItemWidth(), height = ImGui::GetFrameHeight() * 0.55f;
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const bool over = level * 100.0f >= (float)threshold;
  draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), IM_COL32(40, 40, 46, 255), 3.0f);
  draw->AddRectFilled(at, ImVec2(at.x + width * std::clamp(level, 0.0f, 1.0f), at.y + height),
                      !open_mic || over ? IM_COL32(80, 200, 110, 255) : IM_COL32(120, 120, 128, 255), 3.0f);
  if (open_mic) {
    const float x = at.x + width * threshold / 100.0f;
    draw->AddLine(ImVec2(x, at.y - 2), ImVec2(x, at.y + height + 2), IM_COL32(255, 210, 60, 255), 2.0f);
  }
  ImGui::Dummy(ImVec2(width, height));
  ImGui::SameLine();
  ImGui::TextUnformatted(open_mic ? (over ? "Signal: sending" : "Signal: below threshold") : "Signal");
}

// Who is talking, while voice chat runs: a small list in the bottom-left corner (clear of the damage
// displays and the FPS counter): "You" while your microphone goes out, then each player heard right now.
static void draw_voice_overlay() {
  if (!host::voice::session_active()) return;
  const host::voice::Settings cfg = host::voice::settings();
  if (cfg.muted) {   // the easy mute: say so, and how to undo it
    const OverlayBounds bounds = overlay_bounds();
    ImGui::SetNextWindowPos(ImVec2(bounds.left + 12, bounds.bottom - 12), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("VoiceMuted", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
    clamp_overlay_window();
    if (cfg.mute_key == 0x74) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "Voice chat muted (F5)");
    else ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "Voice chat muted");
    ImGui::End();
    return;
  }
  const auto names = slippi::online::player_names_for_overlay();
  const bool me = host::voice::sending();
  bool others = false;
  for (int p = 0; p < 4; ++p) if (host::voice::talking(p)) others = true;
  if (!me && !others) return;
  const OverlayBounds bounds = overlay_bounds();
  ImGui::SetNextWindowPos(ImVec2(bounds.left + 12, bounds.bottom - 12), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
  ImGui::SetNextWindowBgAlpha(0.55f);
  ImGui::Begin("VoiceTalking", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                            ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
  clamp_overlay_window();
  const ImVec4 green(0.45f, 0.9f, 0.55f, 1.0f);
  if (me) ImGui::TextColored(green, "\xE2\x97\x8F You");
  for (int p = 0; p < 4; ++p)
    if (host::voice::talking(p))
      ImGui::TextColored(green, "\xE2\x97\x8F P%d %s", p + 1, names[p].c_str());
  ImGui::End();
}

static bool settings_voice_chat() {
  bool changed = false;
  host::voice::Settings v = host::voice::settings();
  ImGui::Spacing();
  ImGui::TextUnformatted("Voice chat");
  ImGui::TextDisabled("Talk with the other players in YouGame matches. Never in Slippi matches.");
  if (settings_toggle("Voice chat", &v.enabled)) changed = true;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Off by default. You hear and talk to the other players of a YouGame match who turned it on too.\n"
                      "A change applies from your next match.");
  ImGui::BeginDisabled(!v.enabled);
  if (settings_toggle("Mute voice chat", &v.muted)) changed = true;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Nobody is heard and your microphone is not sent, until you turn it off again. The mute key does the same\n"
                      "in game (F5 unless changed below). Voice chat stays on, so unmuting needs no new match.");
  {
    struct Key { const char* name; int code; };
    static const Key keys[] = {{"None", 0}, {"F2", 0x71}, {"F3", 0x72}, {"F4", 0x73}, {"F5", 0x74}, {"M", 'M'}, {"Pause", 0x13}, {"Scroll Lock", 0x91}};
    const char* names[sizeof keys / sizeof keys[0]];
    int choice = 0;
    for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); ++i) { names[i] = keys[i].name; if (keys[i].code == v.mute_key) choice = i; }
    if (settings_combo("Mute key", &choice, names, (int)(sizeof keys / sizeof keys[0]))) { v.mute_key = keys[choice].code; changed = true; }
  }

  // Microphone
  static std::vector<host::voice::Device> mics;
  static bool listed = false;
  if (!listed) { mics = host::voice::list_microphones(); listed = true; }
  std::string current = "Default microphone";
  for (const auto& d : mics) if (d.id == v.device) current = d.name;
  if (settings_begin_combo("Microphone", current.c_str())) {
    if (settings_widgets::Selectable("Default microphone", v.device.empty())) { v.device.clear(); changed = true; }
    for (const auto& d : mics)
      if (settings_widgets::Selectable(d.name.c_str(), d.id == v.device)) { v.device = d.id; changed = true; }
    settings_end_combo();
  }
  ImGui::SameLine();
  if (settings_widgets::Button("Refresh")) listed = false;

  const char* modes[] = {"Push to talk", "Open mic"};
  if (settings_combo("Mode", &v.mode, modes, 2)) changed = true;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Push to talk: you are heard only while you hold the button.\n"
                      "Open mic: you are heard whenever your signal is over the threshold.");
  if (v.mode == 0) {
    if (settings_toggle("D-pad Down is push to talk", &v.dpad_down)) changed = true;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Hold D-pad Down on your controller to talk, in menus and in matches. Works with every\n"
                        "controller and button layout. While voice chat runs it does not mark the session trace.");
    struct Key { const char* name; int code; };
    static const Key keys[] = {{"None", 0}, {"V", 'V'}, {"B", 'B'}, {"T", 'T'}, {"G", 'G'}, {"Caps Lock", 0x14}, {"Left Alt", 0xA4}, {"Mouse 4", 0x05}, {"Mouse 5", 0x06}};
    const char* names[sizeof keys / sizeof keys[0]];
    int choice = 0;
    for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); ++i) { names[i] = keys[i].name; if (keys[i].code == v.key) choice = i; }
    if (settings_combo("Push to talk key", &choice, names, (int)(sizeof keys / sizeof keys[0]))) { v.key = keys[choice].code; changed = true; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A keyboard key (or mouse side button) that works as push to talk too, while the game has focus.");
  }

  // Signal, gain and threshold. Drawing the meter keeps the microphone open while this page is shown.
  if (v.enabled) host::voice::meter_keepalive();
  voice_meter(v.enabled ? host::voice::mic_level() : 0.0f, v.threshold, v.mode == 1);
  const std::string error = host::voice::microphone_error();
  if (!error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f), "%s", error.c_str());
  if (settings_slider("Microphone gain", &v.gain, 0, 400, "%d%%")) changed = true;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("How loud your microphone is before anything else. Speak normally: the meter should reach the middle.");
  if (v.mode == 1) {
    if (settings_slider("Open mic threshold", &v.threshold, 0, 100, "%d")) changed = true;
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("The yellow line on the meter. Your voice goes out while the signal is over it, and for a\n"
                        "quarter second after, so word ends are not cut. Raise it until breathing and keys stay grey.");
  }
  bool monitor = host::voice::monitor();
  if (settings_toggle("Test microphone (hear yourself)", &monitor)) host::voice::set_monitor(monitor && v.enabled);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Plays your microphone back to you through the same codec the other players hear.\n"
                      "Open mic plays only over the threshold. Use headphones.");
  if (!v.enabled && host::voice::monitor()) host::voice::set_monitor(false);

  // Hearing
  if (settings_slider("Voices volume", &v.volume, 0, 200, "%d%%")) changed = true;
  if (settings_slider("Hearing range", &v.range, 60, 1000, "%d")) changed = true;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("How far apart two fighters can be and still hear each other, in stage units. Full volume up\n"
                      "close, fading to silence at this distance. 260: across Final Destination is a murmur, blast zone\n"
                      "to blast zone is silent. Menus are always full volume.");
  const char* placements[] = {"2D: left/right and distance", "3D (beta): adds height, distance tone and echo"};
  if (settings_combo("Placement", &v.placement, placements, 2)) changed = true;
  {
    // Voice quality (owner 11-30): near lossless by default, then down for slower connections.
    static const int kKbps[] = {320, 256, 192, 128, 96, 64, 32};
    static const char* kNames[] = {"320 kbps (best)", "256 kbps", "192 kbps", "128 kbps", "96 kbps", "64 kbps", "32 kbps (least data)"};
    int pick = 0;
    for (int i = 0; i < 7; ++i) if (v.quality >= kKbps[i]) { pick = i; break; } else pick = i;
    if (settings_combo("Voice quality", &pick, kNames, 7)) { v.quality = kKbps[std::clamp(pick, 0, 6)]; changed = true; }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("How clear your voice is sent. 320 kbps is near lossless; lower uses less of your connection.\n"
                        "Players on 1.0.48 or older get at most 96 kbps from you.");
  }
  if (settings_toggle("Save voice chat in replays", &v.record_replays)) changed = true;
  if (settings_toggle("Voice icon over a talking player", &v.talk_icons)) changed = true;
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("In a match, the speaker in the player's colour over the tag of each player who is talking (you too while you send).");
  {
    static const char* const door_styles[] = {"Badge at the top right", "Mic chip at the bottom", "Off"};
    if (settings_combo("Voice icons on the lobby's doors", &v.door_icons, door_styles, 3)) changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("On the Friends lobby's select, each player with voice chat on: green while they talk,\n"
                                                 "crossed out while you have them muted. Players without voice show nothing.");
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Your replays keep the match's voice chat (a .voice file beside the replay), and it plays\n"
                      "with the replay. Only on your PC; delete the .voice file to remove it.");

  // The players of this match, each with a mute switch.
  const auto names = slippi::online::player_names_for_overlay();
  bool any = false;
  for (int p = 0; p < 4; ++p) {
    if (names[p].empty()) continue;
    if (!any) { ImGui::TextDisabled("Players in this match"); any = true; }
    bool mute = host::voice::muted(p);
    char label[96];
    std::snprintf(label, sizeof label, "Mute %s (P%d)%s", names[p].c_str(), p + 1, host::voice::talking(p) ? "  talking" : "");
    if (settings_toggle(label, &mute)) host::voice::set_muted(p, mute);
  }
  ImGui::EndDisabled();
  if (changed) host::voice::configure(v);
  return changed;
}
