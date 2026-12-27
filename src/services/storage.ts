import {
  DEFAULT_SETTINGS,
  INITIAL_CONVERSATIONS,
  INITIAL_DEVICES,
  INITIAL_GAMES,
  INITIAL_MEMORIES,
} from "../data/defaults";
import type {
  Conversation,
  DeviceProfile,
  GameProfile,
  MemoryItem,
  OrbitExportBundle,
  OrbitSettings,
} from "../types/orbit";

const KEYS = {
  conversations: "orbit.v1.conversations",
  memories: "orbit.v1.memories",
  games: "orbit.v1.games",
  devices: "orbit.v1.devices",
  settings: "orbit.v1.settings",
} as const;

function readJson<T>(key: string, fallback: T): T {
  try {
    const raw = window.localStorage.getItem(key);
    if (!raw) return fallback;
    const parsed = JSON.parse(raw) as T;
    return parsed ?? fallback;
  } catch {
    return fallback;
  }
}

function writeJson<T>(key: string, value: T): boolean {
  try {
    window.localStorage.setItem(key, JSON.stringify(value));
    return true;
  } catch {
    return false;
  }
}

export function loadConversations(): Conversation[] {
  const data = readJson<Conversation[]>(KEYS.conversations, INITIAL_CONVERSATIONS);
  return Array.isArray(data) && data.length > 0 ? data : INITIAL_CONVERSATIONS;
}

export function saveConversations(conversations: Conversation[]): boolean {
  return writeJson(KEYS.conversations, conversations);
}

export function loadMemories(): MemoryItem[] {
  const data = readJson<MemoryItem[]>(KEYS.memories, INITIAL_MEMORIES);
  return Array.isArray(data) ? data : INITIAL_MEMORIES;
}

export function saveMemories(memories: MemoryItem[]): boolean {
  return writeJson(KEYS.memories, memories);
}

export function loadGames(): GameProfile[] {
  const data = readJson<GameProfile[]>(KEYS.games, INITIAL_GAMES);
  return Array.isArray(data) ? data : INITIAL_GAMES;
}

export function saveGames(games: GameProfile[]): boolean {
  return writeJson(KEYS.games, games);
}

export function loadDevices(): DeviceProfile[] {
  const data = readJson<DeviceProfile[]>(KEYS.devices, INITIAL_DEVICES);
  return Array.isArray(data) && data.length > 0 ? data : INITIAL_DEVICES;
}

export function saveDevices(devices: DeviceProfile[]): boolean {
  return writeJson(KEYS.devices, devices);
}

export function loadSettings(): OrbitSettings {
  const stored = readJson<Partial<OrbitSettings>>(KEYS.settings, {});
  const mergedOpenAI = {
    ...DEFAULT_SETTINGS.openAICompatible,
    ...(stored.openAICompatible ?? {}),
  };
  if (mergedOpenAI.baseUrl && !stored.openAICompatible?.host) {
    try {
      const parsed = new URL(mergedOpenAI.baseUrl);
      mergedOpenAI.protocol = parsed.protocol === "https:" ? "https" : "http";
      mergedOpenAI.host = parsed.hostname;
      mergedOpenAI.port = parsed.port;
      mergedOpenAI.pathPrefix = parsed.pathname.replace(/\/+$/, "") || "/v1";
    } catch {
      // Keep default host/port if legacy URL was malformed
    }
  }
  return {
    ...DEFAULT_SETTINGS,
    ...stored,
    personality: {
      ...DEFAULT_SETTINGS.personality,
      ...(stored.personality ?? {}),
    },
    openAICompatible: mergedOpenAI,
    voice: {
      ...DEFAULT_SETTINGS.voice,
      ...(stored.voice ?? {}),
    },
  };
}

export function saveSettings(settings: OrbitSettings): boolean {
  return writeJson(KEYS.settings, settings);
}

export function buildExportBundle(data: {
  conversations: Conversation[];
  memories: MemoryItem[];
  games: GameProfile[];
  devices: DeviceProfile[];
  settings: OrbitSettings;
}): OrbitExportBundle {
  return {
    version: 1,
    exportedAt: new Date().toISOString(),
    ...data,
  };
}

export function parseImportBundle(raw: string): OrbitExportBundle | null {
  try {
    const parsed = JSON.parse(raw) as Partial<OrbitExportBundle>;
    if (!parsed || typeof parsed !== "object") return null;
    if (!Array.isArray(parsed.conversations) || !Array.isArray(parsed.memories)) {
      return null;
    }
    return {
      version: typeof parsed.version === "number" ? parsed.version : 1,
      exportedAt: typeof parsed.exportedAt === "string" ? parsed.exportedAt : new Date().toISOString(),
      conversations: parsed.conversations,
      memories: parsed.memories,
      games: Array.isArray(parsed.games) ? parsed.games : INITIAL_GAMES,
      devices: Array.isArray(parsed.devices) ? parsed.devices : INITIAL_DEVICES,
      settings: parsed.settings
        ? {
            ...DEFAULT_SETTINGS,
            ...parsed.settings,
            personality: {
              ...DEFAULT_SETTINGS.personality,
              ...(parsed.settings.personality ?? {}),
            },
            openAICompatible: {
              ...DEFAULT_SETTINGS.openAICompatible,
              ...(parsed.settings.openAICompatible ?? {}),
            },
            voice: {
              ...DEFAULT_SETTINGS.voice,
              ...(parsed.settings.voice ?? {}),
            },
          }
        : DEFAULT_SETTINGS,
    };
  } catch {
    return null;
  }
}

export function estimateStorageUsageKB(): number {
  try {
    let bytes = 0;
    for (const key of Object.values(KEYS)) {
      const value = window.localStorage.getItem(key);
      if (value) bytes += value.length * 2;
    }
    return Math.round((bytes / 1024) * 10) / 10;
  } catch {
    return 0;
  }
}
