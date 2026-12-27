import { BookOpen, Check, Info, Plus, Trash2 } from "lucide-react";
import { useState } from "react";
import type { GameProfile } from "../types/orbit";

interface GamesViewProps {
  games: GameProfile[];
  activeGameId: string | null;
  onSetActiveGame: (id: string | null) => void;
  onAddGame: (game: Omit<GameProfile, "id" | "updatedAt">) => void;
  onUpdateGame: (id: string, patch: Partial<GameProfile>) => void;
  onDeleteGame: (id: string) => void;
  onAskOrbitAboutGame: (prompt: string) => void;
}

export function GamesView({
  games,
  activeGameId,
  onSetActiveGame,
  onAddGame,
  onUpdateGame,
  onDeleteGame,
  onAskOrbitAboutGame,
}: GamesViewProps) {
  const [selectedId, setSelectedId] = useState<string>(activeGameId ?? games[0]?.id ?? "");
  const [showAddForm, setShowAddForm] = useState(false);
  const [newTitle, setNewTitle] = useState("");
  const [newPlatform, setNewPlatform] = useState<GameProfile["platform"]>("PS5");

  const [newTaskLabel, setNewTaskLabel] = useState("");
  const [newTaskGroup, setNewTaskGroup] = useState("Progression");

  const [showGuideForm, setShowGuideForm] = useState(false);
  const [guideTitle, setGuideTitle] = useState("");
  const [guideCategory, setGuideCategory] = useState("Strategy");
  const [guideContent, setGuideContent] = useState("");

  const selectedGame = games.find((g) => g.id === selectedId) ?? games[0] ?? null;

  const handleCreateGame = (e: React.FormEvent) => {
    e.preventDefault();
    const title = newTitle.trim();
    if (!title) return;
    onAddGame({
      title,
      platform: newPlatform,
      status: "Playing",
      currentGoal: "",
      loadout: "",
      notes: "",
      checklist: [],
      guides: [],
    });
    setNewTitle("");
    setShowAddForm(false);
  };

  const handleAddChecklist = (e: React.FormEvent) => {
    e.preventDefault();
    if (!selectedGame || !newTaskLabel.trim()) return;
    onUpdateGame(selectedGame.id, {
      checklist: [
        ...selectedGame.checklist,
        {
          id: `task-${Date.now()}`,
          label: newTaskLabel.trim(),
          done: false,
          group: newTaskGroup.trim() || "General",
        },
      ],
      updatedAt: Date.now(),
    });
    setNewTaskLabel("");
  };

  const handleToggleChecklist = (taskId: string) => {
    if (!selectedGame) return;
    onUpdateGame(selectedGame.id, {
      checklist: selectedGame.checklist.map((item) =>
        item.id === taskId ? { ...item, done: !item.done } : item,
      ),
      updatedAt: Date.now(),
    });
  };

  const handleDeleteChecklist = (taskId: string) => {
    if (!selectedGame) return;
    onUpdateGame(selectedGame.id, {
      checklist: selectedGame.checklist.filter((item) => item.id !== taskId),
      updatedAt: Date.now(),
    });
  };

  const handleAddGuide = (e: React.FormEvent) => {
    e.preventDefault();
    if (!selectedGame || !guideTitle.trim() || !guideContent.trim()) return;
    onUpdateGame(selectedGame.id, {
      guides: [
        {
          id: `guide-${Date.now()}`,
          title: guideTitle.trim(),
          category: guideCategory.trim() || "Guide",
          content: guideContent.trim(),
          updatedAt: Date.now(),
        },
        ...selectedGame.guides,
      ],
      updatedAt: Date.now(),
    });
    setGuideTitle("");
    setGuideContent("");
    setShowGuideForm(false);
  };

  const handleDeleteGuide = (guideId: string) => {
    if (!selectedGame) return;
    onUpdateGame(selectedGame.id, {
      guides: selectedGame.guides.filter((g) => g.id !== guideId),
      updatedAt: Date.now(),
    });
  };

  return (
    <div className="mx-auto w-full max-w-6xl space-y-6 pb-24 md:pb-12">
      {/* Header row */}
      <div className="flex flex-col justify-between gap-4 sm:flex-row sm:items-end">
        <div>
          <h1 className="text-2xl font-semibold tracking-tight text-slate-100">
            Gaming Companion
          </h1>
          <p className="mt-1 text-sm text-slate-400">
            Keep local notes, checklists, and guides ready for your active session.
          </p>
        </div>

        <button
          type="button"
          onClick={() => setShowAddForm((prev) => !prev)}
          className="inline-flex h-10 items-center justify-center gap-2 rounded-lg bg-cyan-500 px-4 text-sm font-medium text-slate-950 transition-colors hover:bg-cyan-400 whitespace-nowrap shrink-0"
        >
          <Plus className="h-4 w-4" />
          Add game
        </button>
      </div>

      {/* Honest boundary note */}
      <div className="flex items-start gap-3 rounded-xl border border-white/10 bg-white/[0.025] px-4 py-3 text-xs leading-relaxed text-slate-300">
        <Info className="mt-0.5 h-4 w-4 shrink-0 text-cyan-400" aria-hidden="true" />
        <p>
          Manual companion mode — ORBIT does not read live PS5 gameplay, screen frames, or DualSense
          inputs. Only the notes and checklists saved here are shared with your selected AI provider.
        </p>
      </div>

      {showAddForm && (
        <form
          onSubmit={handleCreateGame}
          className="flex flex-col gap-3 rounded-2xl border border-white/10 bg-[#0d1118] p-4 sm:flex-row sm:items-end"
        >
          <label className="flex-1 text-xs text-slate-400">
            Game title
            <input
              type="text"
              value={newTitle}
              onChange={(e) => setNewTitle(e.target.value)}
              placeholder="e.g. Ghost of Tsushima"
              className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
            />
          </label>
          <label className="sm:w-44 text-xs text-slate-400">
            Platform
            <select
              value={newPlatform}
              onChange={(e) => setNewPlatform(e.target.value as GameProfile["platform"])}
              className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 focus:border-cyan-400/50 focus:outline-none"
            >
              <option value="PS5">PS5</option>
              <option value="PC / Laptop">PC / Laptop</option>
              <option value="Mobile">Mobile</option>
              <option value="Multiplatform">Multiplatform</option>
            </select>
          </label>
          <div className="flex gap-2">
            <button
              type="submit"
              className="h-10 rounded-lg bg-cyan-500 px-4 text-sm font-medium text-slate-950 hover:bg-cyan-400 whitespace-nowrap"
            >
              Create
            </button>
            <button
              type="button"
              onClick={() => setShowAddForm(false)}
              className="h-10 rounded-lg border border-white/10 px-4 text-sm text-slate-300 hover:bg-white/5 whitespace-nowrap"
            >
              Cancel
            </button>
          </div>
        </form>
      )}

      {/* Library Split */}
      <div className="grid grid-cols-1 gap-6 lg:grid-cols-[280px_1fr]">
        {/* Game list */}
        <aside className="space-y-2">
          <div className="flex items-center justify-between px-1 text-xs text-slate-400">
            <span>Library</span>
            <span className="font-mono tabular-nums">{games.length}</span>
          </div>
          <div className="space-y-1">
            {games.map((game) => {
              const selected = selectedGame?.id === game.id;
              const isActiveCompanion = activeGameId === game.id;
              const done = game.checklist.filter((i) => i.done).length;
              return (
                <button
                  key={game.id}
                  type="button"
                  onClick={() => setSelectedId(game.id)}
                  className={`w-full rounded-xl border px-3.5 py-3 text-left transition-colors ${
                    selected
                      ? "border-cyan-400/35 bg-cyan-500/[0.07]"
                      : "border-white/[0.07] bg-[#0d1118] hover:border-white/15"
                  }`}
                >
                  <div className="flex items-center justify-between gap-2">
                    <span className="truncate text-sm font-medium text-slate-100">{game.title}</span>
                    {isActiveCompanion && (
                      <span className="text-[11px] font-medium text-cyan-300 whitespace-nowrap shrink-0">
                        Active
                      </span>
                    )}
                  </div>
                  <div className="mt-1 flex items-center gap-1.5 text-xs text-slate-400">
                    <span>{game.platform}</span>
                    <span aria-hidden="true">·</span>
                    <span>{game.status}</span>
                    {game.checklist.length > 0 && (
                      <>
                        <span aria-hidden="true">·</span>
                        <span className="font-mono tabular-nums">
                          {done}/{game.checklist.length}
                        </span>
                      </>
                    )}
                  </div>
                </button>
              );
            })}
          </div>
        </aside>

        {/* Active game editor */}
        {selectedGame ? (
          <section className="space-y-6 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
            <div className="flex flex-col justify-between gap-4 border-b border-white/10 pb-5 sm:flex-row sm:items-start">
              <div>
                <h2 className="text-xl font-semibold text-slate-100">{selectedGame.title}</h2>
                <div className="mt-1 flex flex-wrap items-center gap-2 text-xs text-slate-400">
                  <span>{selectedGame.platform}</span>
                  <span aria-hidden="true">·</span>
                  <span>{selectedGame.status}</span>
                  <span aria-hidden="true">·</span>
                  <span className="font-mono tabular-nums">
                    {selectedGame.guides.length} guide{selectedGame.guides.length === 1 ? "" : "s"}
                  </span>
                </div>
              </div>

              <div className="flex flex-wrap items-center gap-2">
                <button
                  type="button"
                  onClick={() =>
                    onSetActiveGame(activeGameId === selectedGame.id ? null : selectedGame.id)
                  }
                  className={`inline-flex h-9 items-center rounded-lg px-3.5 text-xs font-medium transition-colors whitespace-nowrap ${
                    activeGameId === selectedGame.id
                      ? "bg-cyan-500/15 text-cyan-200 border border-cyan-400/35"
                      : "bg-white/5 text-slate-200 border border-white/10 hover:bg-white/10"
                  }`}
                >
                  {activeGameId === selectedGame.id ? "Active companion" : "Set as active"}
                </button>
                <button
                  type="button"
                  onClick={() =>
                    onAskOrbitAboutGame(
                      `Summarize my open checklist and loadout for ${selectedGame.title}.`,
                    )
                  }
                  className="inline-flex h-9 items-center rounded-lg border border-white/10 px-3.5 text-xs text-slate-200 transition-colors hover:border-cyan-400/35 hover:text-cyan-200 whitespace-nowrap"
                >
                  Ask ORBIT
                </button>
                {games.length > 1 && (
                  <button
                    type="button"
                    onClick={() => {
                      onDeleteGame(selectedGame.id);
                      const fallback = games.find((g) => g.id !== selectedGame.id);
                      if (fallback) setSelectedId(fallback.id);
                    }}
                    aria-label={`Delete ${selectedGame.title}`}
                    className="inline-flex h-9 w-9 items-center justify-center rounded-lg border border-white/10 text-slate-400 hover:border-rose-400/30 hover:text-rose-300"
                  >
                    <Trash2 className="h-3.5 w-3.5" />
                  </button>
                )}
              </div>
            </div>

            {/* Session fields */}
            <div className="grid grid-cols-1 gap-4 sm:grid-cols-2">
              <label className="text-xs text-slate-400">
                Status
                <select
                  value={selectedGame.status}
                  onChange={(e) =>
                    onUpdateGame(selectedGame.id, {
                      status: e.target.value as GameProfile["status"],
                      updatedAt: Date.now(),
                    })
                  }
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 focus:border-cyan-400/50 focus:outline-none"
                >
                  <option value="Playing">Playing</option>
                  <option value="Backlog">Backlog</option>
                  <option value="Completed">Completed</option>
                </select>
              </label>

              <label className="text-xs text-slate-400">
                Current goal
                <input
                  type="text"
                  value={selectedGame.currentGoal}
                  onChange={(e) =>
                    onUpdateGame(selectedGame.id, {
                      currentGoal: e.target.value,
                      updatedAt: Date.now(),
                    })
                  }
                  placeholder="Next milestone or boss target"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>

              <label className="text-xs text-slate-400 sm:col-span-2">
                Build / loadout
                <input
                  type="text"
                  value={selectedGame.loadout}
                  onChange={(e) =>
                    onUpdateGame(selectedGame.id, {
                      loadout: e.target.value,
                      updatedAt: Date.now(),
                    })
                  }
                  placeholder="Weapons, armor, skills, or party composition"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>

              <label className="text-xs text-slate-400 sm:col-span-2">
                Personal session notes
                <textarea
                  rows={3}
                  value={selectedGame.notes}
                  onChange={(e) =>
                    onUpdateGame(selectedGame.id, {
                      notes: e.target.value,
                      updatedAt: Date.now(),
                    })
                  }
                  placeholder="Write reminders, boss patterns, or lore threads to keep handy…"
                  className="mt-1.5 w-full rounded-lg border border-white/10 bg-[#080c12] p-3 text-sm leading-relaxed text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>
            </div>

            {/* Interactive Checklist */}
            <div className="space-y-3 border-t border-white/10 pt-5">
              <div className="flex items-center justify-between">
                <h3 className="text-sm font-semibold text-slate-100">Session checklist</h3>
                <span className="font-mono text-xs tabular-nums text-slate-400">
                  {selectedGame.checklist.filter((c) => c.done).length}/{selectedGame.checklist.length} done
                </span>
              </div>

              <div className="divide-y divide-white/[0.06] rounded-xl border border-white/[0.08] bg-[#0a0e14]">
                {selectedGame.checklist.length === 0 ? (
                  <p className="px-4 py-4 text-xs text-slate-500">
                    No tasks added yet. Add a quest step, upgrade, or boss prep note below.
                  </p>
                ) : (
                  selectedGame.checklist.map((item) => (
                    <div key={item.id} className="flex items-center gap-3 px-3.5 py-2.5">
                      <button
                        type="button"
                        onClick={() => handleToggleChecklist(item.id)}
                        aria-label={`Mark ${item.label} as ${item.done ? "incomplete" : "complete"}`}
                        className={`flex h-5 w-5 shrink-0 items-center justify-center rounded border transition-colors ${
                          item.done
                            ? "border-cyan-400 bg-cyan-500 text-slate-950"
                            : "border-slate-600 hover:border-cyan-400/60"
                        }`}
                      >
                        {item.done && <Check className="h-3.5 w-3.5" />}
                      </button>
                      <div className="min-w-0 flex-1">
                        <span
                          className={`text-sm ${item.done ? "text-slate-500 line-through" : "text-slate-200"}`}
                        >
                          {item.label}
                        </span>
                        <span className="ml-2 text-xs text-slate-500">{item.group}</span>
                      </div>
                      <button
                        type="button"
                        onClick={() => handleDeleteChecklist(item.id)}
                        aria-label={`Remove ${item.label}`}
                        className="inline-flex h-7 w-7 items-center justify-center rounded text-slate-500 hover:text-rose-300"
                      >
                        <Trash2 className="h-3.5 w-3.5" />
                      </button>
                    </div>
                  ))
                )}
              </div>

              <form onSubmit={handleAddChecklist} className="flex flex-col gap-2 sm:flex-row">
                <input
                  type="text"
                  value={newTaskLabel}
                  onChange={(e) => setNewTaskLabel(e.target.value)}
                  placeholder="Add checklist item…"
                  className="h-10 flex-1 rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
                <input
                  type="text"
                  value={newTaskGroup}
                  onChange={(e) => setNewTaskGroup(e.target.value)}
                  placeholder="Category"
                  className="h-10 sm:w-36 rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
                <button
                  type="submit"
                  className="h-10 rounded-lg border border-white/10 bg-white/5 px-4 text-sm text-slate-200 transition-colors hover:bg-white/10 whitespace-nowrap"
                >
                  Add task
                </button>
              </form>
            </div>

            {/* Guides */}
            <div className="space-y-3 border-t border-white/10 pt-5">
              <div className="flex items-center justify-between">
                <h3 className="flex items-center gap-2 text-sm font-semibold text-slate-100">
                  <BookOpen className="h-4 w-4 text-cyan-400" aria-hidden="true" />
                  Saved guides
                </h3>
                <button
                  type="button"
                  onClick={() => setShowGuideForm((prev) => !prev)}
                  className="text-xs font-medium text-cyan-300 hover:text-cyan-200"
                >
                  {showGuideForm ? "Cancel" : "Add guide"}
                </button>
              </div>

              {showGuideForm && (
                <form
                  onSubmit={handleAddGuide}
                  className="space-y-3 rounded-xl border border-white/10 bg-[#0a0e14] p-4"
                >
                  <div className="grid grid-cols-1 gap-3 sm:grid-cols-3">
                    <input
                      type="text"
                      value={guideTitle}
                      onChange={(e) => setGuideTitle(e.target.value)}
                      placeholder="Guide title"
                      className="h-10 sm:col-span-2 rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                    />
                    <input
                      type="text"
                      value={guideCategory}
                      onChange={(e) => setGuideCategory(e.target.value)}
                      placeholder="Category"
                      className="h-10 rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                    />
                  </div>
                  <textarea
                    rows={3}
                    value={guideContent}
                    onChange={(e) => setGuideContent(e.target.value)}
                    placeholder="Concise strategy notes, timings, or route reminders…"
                    className="w-full rounded-lg border border-white/10 bg-[#080c12] p-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                  />
                  <button
                    type="submit"
                    className="h-9 rounded-lg bg-cyan-500 px-4 text-xs font-medium text-slate-950 hover:bg-cyan-400"
                  >
                    Save guide
                  </button>
                </form>
              )}

              {selectedGame.guides.length === 0 ? (
                <p className="text-xs text-slate-500">No guides saved for this game yet.</p>
              ) : (
                <div className="space-y-3">
                  {selectedGame.guides.map((guide) => (
                    <article
                      key={guide.id}
                      className="rounded-xl border border-white/[0.08] bg-[#0a0e14] p-4"
                    >
                      <div className="flex items-start justify-between gap-3">
                        <div>
                          <h4 className="text-sm font-medium text-slate-100">{guide.title}</h4>
                          <p className="mt-0.5 text-xs text-slate-500">{guide.category}</p>
                        </div>
                        <button
                          type="button"
                          onClick={() => handleDeleteGuide(guide.id)}
                          aria-label={`Delete guide ${guide.title}`}
                          className="inline-flex h-7 w-7 items-center justify-center rounded text-slate-500 hover:text-rose-300"
                        >
                          <Trash2 className="h-3.5 w-3.5" />
                        </button>
                      </div>
                      <p className="mt-2.5 text-sm leading-relaxed text-slate-300">
                        {guide.content}
                      </p>
                    </article>
                  ))}
                </div>
              )}
            </div>
          </section>
        ) : (
          <div className="rounded-2xl border border-white/10 bg-[#0d1118] p-8 text-center text-sm text-slate-400">
            Add your first game profile to track notes and checklists offline.
          </div>
        )}
      </div>
    </div>
  );
}
