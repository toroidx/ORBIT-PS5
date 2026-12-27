import type {
  Conversation,
  DeviceProfile,
  EndpointPresetId,
  GameProfile,
  MemoryItem,
  OrbitSettings,
  TonePresetId,
} from "../types/orbit";

export interface TonePresetMeta {
  id: TonePresetId;
  label: string;
  summary: string;
  prompt: string;
}

export const TONE_PRESETS: TonePresetMeta[] = [
  {
    id: "jarvis",
    label: "Quiet JARVIS",
    summary: "Calm, composed, observant, understated wit.",
    prompt:
      "Speak with calm precision and quiet composure, like a subtle personal chief-of-staff inspired by JARVIS. Stay grounded, never theatrical or loud. Keep answers crisp and immediately useful during a gaming session.",
  },
  {
    id: "tactical",
    label: "Tactical Co-op",
    summary: "Direct callouts, boss phases, build tradeoffs.",
    prompt:
      "Focus on crisp tactical guidance: positioning, stamina/resource discipline, boss phases, and build synergies. Structure complex advice into short scannable lines.",
  },
  {
    id: "archivist",
    label: "Lore Archivist",
    summary: "Thoughtful worldbuilding and spoiler-safe context.",
    prompt:
      "Act as a spoiler-safe lore archivist. Connect story threads, item descriptions, and character motivations clearly without spoiling future chapters unless asked.",
  },
  {
    id: "concise",
    label: "Concise Coach",
    summary: "Minimal prose, rapid answers mid-session.",
    prompt:
      "Give the shortest accurate answer possible. Lead with the exact step, number, or rule first. Add nuance only if asked.",
  },
];

export interface EndpointPreset {
  id: EndpointPresetId;
  label: string;
  protocol: "http" | "https";
  host: string;
  port: string;
  pathPrefix: string;
  defaultUrl: string;
  defaultModel: string;
  note: string;
}

export const ENDPOINT_PRESETS: EndpointPreset[] = [
  {
    id: "pocketpal",
    label: "PocketPal (OnePlus LAN)",
    protocol: "http",
    host: "192.168.1.50",
    port: "8080",
    pathPrefix: "/v1",
    defaultUrl: "http://192.168.1.50:8080/v1",
    defaultModel: "",
    note: "Enter your OnePlus phone's local Wi-Fi or hotspot IP and port while PocketPal's API server is running.",
  },
  {
    id: "ollama",
    label: "Ollama (Laptop)",
    protocol: "http",
    host: "localhost",
    port: "11434",
    pathPrefix: "/v1",
    defaultUrl: "http://localhost:11434/v1",
    defaultModel: "llama3.2:3b",
    note: "Start Ollama with OLLAMA_ORIGINS=\"*\" when connecting directly from a browser origin.",
  },
  {
    id: "lmstudio",
    label: "LM Studio (Laptop)",
    protocol: "http",
    host: "localhost",
    port: "1234",
    pathPrefix: "/v1",
    defaultUrl: "http://localhost:1234/v1",
    defaultModel: "",
    note: "Enable Local Server and CORS inside LM Studio Developer settings.",
  },
  {
    id: "llamacpp",
    label: "llama.cpp server",
    protocol: "http",
    host: "localhost",
    port: "8080",
    pathPrefix: "/v1",
    defaultUrl: "http://localhost:8080/v1",
    defaultModel: "",
    note: "Standard OpenAI-compatible HTTP server bundled with llama.cpp.",
  },
  {
    id: "custom",
    label: "Custom OpenAI-Compatible",
    protocol: "http",
    host: "localhost",
    port: "8000",
    pathPrefix: "/v1",
    defaultUrl: "http://localhost:8000/v1",
    defaultModel: "",
    note: "Any self-hosted server exposing /v1/models and /v1/chat/completions (including a future PS5-hosted backend).",
  },
];

export const DEFAULT_SETTINGS: OrbitSettings = {
  activeProvider: "offline",
  geminiModel: "gemini-helium",
  personality: {
    assistantName: "ORBIT",
    tonePreset: "jarvis",
    verbosity: "brief",
    customInstructions:
      "Never pretend to read live PS5 gameplay, screen frames, or controller sensors. Rely only on what I tell you and my saved local game notes.",
  },
  openAICompatible: {
    presetId: "pocketpal",
    protocol: "http",
    host: "192.168.1.50",
    port: "8080",
    pathPrefix: "/v1",
    baseUrl: "http://192.168.1.50:8080/v1",
    model: "",
    temperature: 0.5,
    maxTokens: 512,
    useStreaming: true,
    requireToken: false,
    autoFallbackToOffline: true,
  },
  voice: {
    ttsEnabled: true,
    autoSpeak: false,
    voiceURI: "",
    rate: 1.0,
    pitch: 0.96,
    sttLanguage: "en-US",
  },
  activeGameId: "elden-ring",
  includeMemoryInContext: true,
  includeActiveGameInContext: true,
};

export const INITIAL_MEMORIES: MemoryItem[] = [
  {
    id: "mem-spoiler",
    text: "Keep game hints spoiler-free unless I explicitly ask for full walkthrough details.",
    category: "preference",
    createdAt: Date.now() - 86400000 * 3,
    pinned: true,
  },
  {
    id: "mem-setup",
    text: "Primary gaming platform is PS5; planning to connect PocketPal on a OnePlus phone as a local LAN model server.",
    category: "hardware",
    createdAt: Date.now() - 86400000 * 2,
    pinned: true,
  },
  {
    id: "mem-style",
    text: "Prefer concise, calm guidance during boss attempts and longer tactical notes between sessions.",
    category: "game",
    createdAt: Date.now() - 86400000,
    pinned: false,
  },
];

export const INITIAL_GAMES: GameProfile[] = [
  {
    id: "elden-ring",
    title: "Elden Ring",
    platform: "PS5",
    status: "Playing",
    currentGoal: "Finish exploring Altus Plateau and reach Leyndell Royal Capital with Vigor at 40.",
    loadout: "Dex / Faith · Uchigatana +14 (Keen), Finger Seal, Brass Shield, Dragoncrest talisman.",
    notes:
      "Remember to exhaust NPC dialogue at Roundtable Hold after each Great Rune. Keep Flame, Grant Me Strength ready for fire/physical burst windows.",
    checklist: [
      { id: "er-1", label: "Level Vigor to 40 before entering Leyndell", done: false, group: "Character" },
      { id: "er-2", label: "Collect Smithing-Stone Miner's Bell Bearing [2]", done: true, group: "Upgrades" },
      { id: "er-3", label: "Clear Shaded Castle side path", done: false, group: "Exploration" },
      { id: "er-4", label: "Check Millicent questline at Erdtree-Gazing Hill", done: false, group: "Quests" },
    ],
    guides: [
      {
        id: "er-g1",
        title: "Calm Boss Attempt Routine",
        category: "Strategy",
        content:
          "Spend the first two attempts strictly observing punish windows without healing panic. Roll into sweeping attacks rather than away, and keep one stamina tick reserved before every charged heavy.",
        updatedAt: Date.now() - 86400000 * 2,
      },
      {
        id: "er-g2",
        title: "Pre-Boss Flask & Buff Order",
        category: "Preparation",
        content:
          "Apply Golden Vow first (longer duration), Flask of Wondrous Physick second, and Flame, Grant Me Strength right before crossing the fog gate.",
        updatedAt: Date.now() - 86400000,
      },
    ],
    updatedAt: Date.now() - 3600000 * 4,
  },
  {
    id: "helldivers-2",
    title: "Helldivers 2",
    platform: "PS5",
    status: "Playing",
    currentGoal: "Unlock remaining Eagle cooldown ship modules with Rare Samples.",
    loadout: "Balanced squad flex · Sickle, Senator, Eagle Airstrike, Orbital Precision, Shield Pack.",
    notes:
      "Ping patrols before engaging on Suicide Mission+. Use Eagle Airstrike perpendicular to fabricator vents for reliable clears.",
    checklist: [
      { id: "hd-1", label: "Farm 40 Rare Samples for hangar upgrade", done: false, group: "Ship Modules" },
      { id: "hd-2", label: "Practice fast Railgun/Precision timing on Chargers", done: true, group: "Combat" },
    ],
    guides: [
      {
        id: "hd-g1",
        title: "Solo Sample Extraction Rhythm",
        category: "Tactics",
        content:
          "Drop dropped sample containers directly at the extraction pad whenever passing near the center of the map. Rotate light armor with Radar Booster for cleaner stealth loops.",
        updatedAt: Date.now() - 86400000 * 4,
      },
    ],
    updatedAt: Date.now() - 86400000,
  },
  {
    id: "bg3",
    title: "Baldur's Gate 3",
    platform: "PC / Laptop",
    status: "Backlog",
    currentGoal: "Start Act 2 Shadow-Cursed Lands with a Light Cleric support build.",
    loadout: "Tav (Swords Bard), Shadowheart (Light Cleric), Lae'zel (Battle Master), Gale (Evocation).",
    notes:
      "Save Inspiration rolls for high-leverage Act 2 persuasion checks. Keep Daylight prepared for shadow encounters.",
    checklist: [
      { id: "bg-1", label: "Respec Shadowheart to Light Domain at Withers", done: false, group: "Party" },
      { id: "bg-2", label: "Craft Adamantine Shield at Grymforge", done: true, group: "Gear" },
    ],
    guides: [
      {
        id: "bg-g1",
        title: "Initiative & Action Economy",
        category: "Combat",
        content:
          "High dexterity or Alert keeps your party acting together on turn one. Group-hiding before encounters reliably triggers Surprise rounds for clean openers.",
        updatedAt: Date.now() - 86400000 * 7,
      },
    ],
    updatedAt: Date.now() - 86400000 * 5,
  },
];

export const INITIAL_DEVICES: DeviceProfile[] = [
  {
    id: "ps5",
    name: "PlayStation 5",
    subtitle: "Living Room Console · Manual Companion",
    connectionLabel: "Not linked (no hardware access)",
    isSimulated: true,
    endpointNote: "Web browsers cannot read PS5 gameplay frames, party audio, or DualSense controller state.",
    ipAddress: "",
    port: "",
    notes: "Use the Games tab to track active quests, loadouts, and boss checklists manually while playing on PS5. ORBIT's modular provider layer is ready to add a PS5-hosted inference endpoint later if one becomes available.",
    capabilities: [
      {
        label: "Game notes & checklists",
        implemented: true,
        detail: "Manually updated in Games view and attached to ORBIT's context.",
      },
      {
        label: "Voice Q&A from nearby phone/laptop",
        implemented: true,
        detail: "Use hands-free mic input via browser Speech Recognition.",
      },
      {
        label: "Live screen / gameplay reading",
        implemented: false,
        detail: "Not implemented. Browsers have no direct PS5 video feed access.",
      },
      {
        label: "PS5-hosted inference backend slot",
        implemented: false,
        detail: "Modular adapter ready for future OpenAI-compatible LAN hosting.",
      },
    ],
  },
  {
    id: "phone",
    name: "OnePlus Phone (PocketPal)",
    subtitle: "Local Inference Host · OpenAI-Compatible",
    connectionLabel: "Disconnected",
    isSimulated: false,
    endpointNote: "Point ORBIT's OpenAI-compatible provider to PocketPal's local LAN IP and port on the same Wi-Fi or hotspot.",
    ipAddress: "192.168.1.50",
    port: "8080",
    notes: "Tip: Serving ORBIT over HTTPS can block plain HTTP LAN requests (mixed content). Run ORBIT locally over HTTP on your home network when connecting directly to PocketPal.",
    capabilities: [
      {
        label: "Configurable LAN IP, port & optional API key",
        implemented: true,
        detail: "Supports Bearer auth stored in session memory only.",
      },
      {
        label: "/v1/models connection & model ID probe",
        implemented: true,
        detail: "Reports real latency, loaded model IDs, and auth/model errors.",
      },
      {
        label: "Automatic fallback to Offline Engine",
        implemented: true,
        detail: "Transparently falls back when PocketPal is unreachable or offline.",
      },
      {
        label: "Automatic mDNS phone discovery",
        implemented: false,
        detail: "Not available in standard web browsers; enter local IP manually.",
      },
    ],
  },
  {
    id: "laptop",
    name: "Laptop / Workstation",
    subtitle: "Local Browser Host · Ollama / LM Studio",
    connectionLabel: "Local browser ready",
    isSimulated: false,
    endpointNote: "Runs ORBIT directly and can host local LLMs via Ollama (11434), LM Studio (1234), or llama.cpp (8080).",
    ipAddress: "localhost",
    port: "11434",
    notes: "For Ollama browser calls, enable CORS origins for your local URL before testing the connection.",
    capabilities: [
      {
        label: "Local conversation & memory storage",
        implemented: true,
        detail: "All threads, memories, and game guides stay in browser localStorage.",
      },
      {
        label: "JSON export & restore backups",
        implemented: true,
        detail: "Move your entire ORBIT library between devices offline.",
      },
      {
        label: "Ollama / LM Studio presets",
        implemented: true,
        detail: "Switch local endpoints in one click inside Settings.",
      },
      {
        label: "Desktop global hotkey overlay",
        implemented: false,
        detail: "Placeholder note. Requires a future Electron or Tauri wrapper.",
      },
    ],
  },
];

export const INITIAL_CONVERSATIONS: Conversation[] = [
  {
    id: "conv-welcome",
    title: "Session Ready",
    createdAt: Date.now() - 120000,
    updatedAt: Date.now() - 60000,
    gameId: "elden-ring",
    messages: [
      {
        id: "msg-welcome-1",
        role: "assistant",
        content:
          "Good to see you. I'm ORBIT — running locally right now with your saved memory and **Elden Ring** notes loaded. You can talk or type whenever you need a quick checklist, lore check, or calm second opinion. Whenever you're ready to connect PocketPal on your OnePlus phone or another OpenAI-compatible server, configure its LAN IP and port in **Settings**.",
        timestamp: Date.now() - 60000,
        provider: "offline",
        model: "orbit-offline-engine",
      },
    ],
  },
];
