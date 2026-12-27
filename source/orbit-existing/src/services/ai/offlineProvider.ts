import type { ConnectionStatus } from "../../types/orbit";
import type { AIProvider, ProviderChatRequest, ProviderChatResponse } from "./types";

function formatTonePrefix(tone: string, name: string): string {
  switch (tone) {
    case "tactical":
      return "";
    case "archivist":
      return "From your local archive: ";
    case "concise":
      return "";
    default:
      return `${name} here — `;
  }
}

function normalize(text: string): string {
  return text.toLowerCase().trim();
}

export const offlineProvider: AIProvider = {
  id: "offline",
  label: "Offline Local Engine",
  shortLabel: "Offline Engine",
  description:
    "Built-in browser companion. Always works offline to recall memories, game checklists, loadouts, and setup guidance without calling any external model.",
  isLocal: true,
  requiresServer: false,

  async checkConnection(): Promise<ConnectionStatus> {
    return {
      state: "ready",
      label: "Offline Engine ready",
      detail: "Running locally in your browser · No external server required",
      latencyMs: 0,
      models: ["orbit-offline-engine"],
      checkedAt: Date.now(),
    };
  },

  async sendMessage(request: ProviderChatRequest): Promise<ProviderChatResponse> {
    const startedAt = Date.now();
    const lastUserMessage = [...request.messages].reverse().find((m) => m.role === "user")?.content ?? "";
    const q = normalize(lastUserMessage);
    const { activeGame, memories, settings } = request;
    const name = settings.personality.assistantName.trim() || "ORBIT";
    const prefix = formatTonePrefix(settings.personality.tonePreset, name);

    // Subtle thinking pause so the core animation reads naturally
    await new Promise((resolve) => setTimeout(resolve, 260));

    let responseText = "";

    if (
      q.includes("ps5") &&
      (q.includes("see") || q.includes("screen") || q.includes("connect") || q.includes("controller") || q.includes("status") || q.includes("live"))
    ) {
      responseText =
        `${prefix}I don't have live access to your PS5 gameplay, screen, or DualSense controller. Everything I know about your session comes strictly from what you share here and your saved notes in **Games**.`;
    } else if (q.includes("pocketpal") || q.includes("oneplus") || q.includes("local server") || q.includes("ollama") || q.includes("lm studio")) {
      responseText =
        `To connect **PocketPal** on your OnePlus phone:\n` +
        `- Keep your phone and this browser on the same Wi-Fi network or hotspot.\n` +
        `- Start PocketPal's local OpenAI-compatible server and note its IP and port (usually \`8080\`).\n` +
        `- Open **Devices → OnePlus Phone** to build the URL, then switch your provider in **Settings** to **OpenAI-Compatible Local**.\n` +
        `- If your browser uses HTTPS, mixed-content rules may block plain \`http://\` LAN requests; running ORBIT locally over HTTP avoids that.`;
    } else if (q.includes("memory") || q.includes("memories") || q.includes("what do you remember")) {
      if (memories.length === 0) {
        responseText = `${prefix}your local memory bank is empty right now. Prefix any message with \`/remember\` to save a preference or note.`;
      } else {
        const lines = memories.slice(0, 8).map((m) => `- **${m.category}**: ${m.text}`);
        responseText = `${prefix}here is what I currently have stored locally (${memories.length} total):\n${lines.join("\n")}`;
      }
    } else if (
      (q.includes("goal") || q.includes("next") || q.includes("checklist") || q.includes("todo") || q.includes("task") || q.includes("quest")) &&
      activeGame
    ) {
      const openTasks = activeGame.checklist.filter((item) => !item.done);
      if (openTasks.length === 0) {
        responseText = `${prefix}all checklist items for **${activeGame.title}** are marked complete. Current goal: ${activeGame.currentGoal || "none set yet."}`;
      } else {
        const list = openTasks.map((item) => `- [ ] ${item.label} (${item.group})`).join("\n");
        responseText =
          `${prefix}for **${activeGame.title}** (${activeGame.platform}):\n` +
          `Current goal: ${activeGame.currentGoal || "Not set"}\n\nOpen checklist:\n${list}`;
      }
    } else if ((q.includes("loadout") || q.includes("build") || q.includes("gear") || q.includes("weapon")) && activeGame) {
      responseText = activeGame.loadout
        ? `${prefix}your saved **${activeGame.title}** loadout:\n- ${activeGame.loadout}\n\nNotes: ${activeGame.notes || "No additional notes yet."}`
        : `${prefix}you haven't saved a loadout for **${activeGame.title}** yet. Add one in the **Games** tab and I'll keep it in context.`;
    } else if ((q.includes("guide") || q.includes("tip") || q.includes("boss") || q.includes("note")) && activeGame) {
      if (activeGame.guides.length > 0) {
        const guideLines = activeGame.guides.slice(0, 3).map((g) => `- **${g.title}** (${g.category}): ${g.content}`);
        responseText = `${prefix}from your **${activeGame.title}** notes & guides:\n${guideLines.join("\n")}`;
      } else {
        responseText = `${prefix}${activeGame.notes || `No guides saved for ${activeGame.title} yet. Add one in Games.`}`;
      }
    } else if (q.includes("hello") || q.includes("hey") || q.includes("hi ") || q === "hi" || q.includes("good morning") || q.includes("good evening")) {
      const gameNote = activeGame
        ? ` Active companion profile: **${activeGame.title}** (${activeGame.checklist.filter((c) => !c.done).length} open checklist items).`
        : "";
      responseText =
        `${prefix}standing by locally.${gameNote} Ask for your open checklist, loadout, saved guides, memories, or PocketPal setup instructions.`;
    } else {
      const contextLine = activeGame
        ? `Active game context: **${activeGame.title}** (${activeGame.checklist.filter((c) => !c.done).length} open tasks).`
        : "No active game profile selected.";
      responseText =
        `${prefix}I'm currently running on the built-in **Offline Engine**, so I can reliably search your local game notes, checklists, loadouts, and memories—without generating open-ended LLM replies.\n\n` +
        `${contextLine}\n\n` +
        `Try asking:\n` +
        `- *"What's next on my checklist?"*\n` +
        `- *"Show my current loadout"*\n` +
        `- *"What do you remember?"*\n` +
        `- *"How do I connect PocketPal on my OnePlus phone?"*\n\n` +
        `Or switch to **OpenAI-Compatible Local** (PocketPal / Ollama / LM Studio) or the optional **Gemini Server Proxy** in **Settings** for full conversational responses.`;
    }

    if (request.onToken) {
      request.onToken(responseText);
    }

    return {
      text: responseText,
      provider: "offline",
      model: "orbit-offline-engine",
      latencyMs: Date.now() - startedAt,
    };
  },
};
