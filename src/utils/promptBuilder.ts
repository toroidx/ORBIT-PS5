import { TONE_PRESETS } from "../data/defaults";
import type { GameProfile, MemoryItem, OrbitSettings } from "../types/orbit";

export function buildSystemPrompt(params: {
  settings: OrbitSettings;
  memories: MemoryItem[];
  activeGame: GameProfile | null;
}): string {
  const { settings, memories, activeGame } = params;
  const { personality, includeMemoryInContext, includeActiveGameInContext } = settings;
  const preset = TONE_PRESETS.find((p) => p.id === personality.tonePreset) ?? TONE_PRESETS[0];

  const verbosityInstruction =
    personality.verbosity === "brief"
      ? "Keep responses tight and concise (usually 1–4 sentences or a short bulleted checklist)."
      : personality.verbosity === "detailed"
        ? "Provide thorough, well-structured guidance with clear sections when helpful."
        : "Balance brevity with clarity. Avoid filler phrases.";

  const sections: string[] = [
    `You are ${personality.assistantName.trim() || "ORBIT"}, a quiet, personal offline-first AI gaming companion.`,
    preset.prompt,
    verbosityInstruction,
    "Honesty rule: You do NOT have live access to PS5 video feeds, console APIs, or DualSense controller hardware. Only reference game details that the user explicitly shares or that appear in the local notes below.",
  ];

  if (personality.customInstructions.trim()) {
    sections.push(`Additional user instructions:\n${personality.customInstructions.trim()}`);
  }

  if (includeMemoryInContext && memories.length > 0) {
    const ordered = [...memories].sort((a, b) => Number(b.pinned) - Number(a.pinned));
    const memoryLines = ordered.slice(0, 18).map((m) => `- [${m.category}] ${m.text}`);
    sections.push(`Saved local memories:\n${memoryLines.join("\n")}`);
  }

  if (includeActiveGameInContext && activeGame) {
    const openTasks = activeGame.checklist
      .filter((item) => !item.done)
      .slice(0, 8)
      .map((item) => `- [ ] ${item.label} (${item.group})`);

    const doneCount = activeGame.checklist.filter((item) => item.done).length;
    const gameLines = [
      `Title: ${activeGame.title} (${activeGame.platform}, ${activeGame.status})`,
      activeGame.currentGoal ? `Current goal: ${activeGame.currentGoal}` : "",
      activeGame.loadout ? `Loadout: ${activeGame.loadout}` : "",
      activeGame.notes ? `Notes: ${activeGame.notes}` : "",
      `Checklist progress: ${doneCount}/${activeGame.checklist.length} done.`,
      openTasks.length > 0 ? `Open tasks:\n${openTasks.join("\n")}` : "",
    ].filter(Boolean);

    sections.push(`Active game companion context:\n${gameLines.join("\n")}`);
  }

  return sections.join("\n\n");
}
