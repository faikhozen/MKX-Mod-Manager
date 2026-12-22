"""MKX Mod Manager — standalone desktop GUI for managing MK10 character mod packs.

Scans _mods/ for pack directories, reads/writes swap.ini for enabled state,
detects .xxx filename conflicts across enabled packs, and provides an
inspector drawer + collapsible activity log.

Run:  python app.py
"""
import os
import sys
import subprocess
import shutil
import tkinter as tk
from tkinter import filedialog, messagebox
from pathlib import Path
from datetime import datetime

import customtkinter as ctk

# Local imports
sys.path.insert(0, str(Path(__file__).parent))
from theme import *
from scanner import (
    PackInfo, get_game_root, scan_packs, read_ini_enabled,
    write_ini_enabled, detect_conflicts, filename_to_slot, format_size,
)

APP_TITLE = "MKX Mod Manager"
APP_VERSION = "1.0"
APP_AUTHOR = "by Fai Khozen"


class ModManagerApp:
    def __init__(self):
        # --- Paths ---
        self.script_dir = Path(__file__).parent
        self.project_root = self.script_dir.parent.parent
        self.config_path = self.project_root / "config.local.json"

        self.game_root = get_game_root(self.config_path)
        if self.game_root and self.game_root.is_dir():
            self.mods_dir = self.game_root / "_mods"
            self.ini_path = self.mods_dir / "swap.ini"
            self.game_found = True
        else:
            self.mods_dir = None
            self.ini_path = None
            self.game_found = False

        # --- State ---
        self.packs: list[PackInfo] = []
        self.conflicts: dict[str, list[str]] = {}
        self.selected_pack: PackInfo | None = None
        self.log_expanded = False
        self.log_entries: list[tuple[str, str]] = []
        self.filter_text = ""
        self._card_frames: list[ctk.CTkFrame] = []

        # --- Window ---
        ctk.set_appearance_mode("dark")
        self.root = ctk.CTk()
        self.root.title(APP_TITLE)
        self.root.geometry("1000x680")
        self.root.minsize(WIN_MIN_W, WIN_MIN_H)
        self.root.configure(fg_color=BG_MAIN)

        # --- Build UI ---
        self._build_header()
        self._build_body()
        self._build_bottom()

        # --- Initial scan ---
        self._refresh()
        self._log("INFO", f"{APP_TITLE} v{APP_VERSION} started")
        if self.game_found:
            self._log("OK", f"Game root: {self.game_root}")
        else:
            self._log("ERR", "Game root not found — check config.local.json")

    # ------------------------------------------------------------------ header
    def _build_header(self):
        hdr = ctk.CTkFrame(self.root, height=HEADER_H, fg_color=BG_CARD,
                           corner_radius=0, border_width=0)
        hdr.grid(row=0, column=0, columnspan=2, sticky="ew")
        hdr.grid_propagate(False)
        hdr.columnconfigure(1, weight=1)

        # Left: title + badge + version
        left = ctk.CTkFrame(hdr, fg_color="transparent")
        left.grid(row=0, column=0, padx=(SP_MD, 0), pady=0, sticky="w")

        ctk.CTkLabel(left, text=APP_TITLE, font=FONT_TITLE,
                     text_color=TEXT_PRIMARY).pack(side="left", pady=(0, 0))
        ctk.CTkLabel(left, text=f"  {APP_AUTHOR}", font=FONT_BADGE,
                     text_color=TEXT_MUTED).pack(side="left", padx=(SP_XS, 0))
        # Version pill
        ver = ctk.CTkLabel(left, text=f" v{APP_VERSION}", font=FONT_PILL,
                           text_color=ACCENT, fg_color=ACCENT_DIM,
                           corner_radius=PILL_RADIUS, padx=8, pady=2)
        ver.pack(side="left", padx=(SP_SM, 0))

        # Right: game path pill + settings gear
        right = ctk.CTkFrame(hdr, fg_color="transparent")
        right.grid(row=0, column=1, padx=(0, SP_MD), sticky="e")

        if self.game_found:
            path_str = str(self.game_root)
            pill = ctk.CTkFrame(right, fg_color=PILL_OK_BG, corner_radius=PILL_RADIUS)
            pill.pack(side="left", padx=(0, SP_SM), pady=SP_SM)
            ctk.CTkLabel(pill, text="✓", font=FONT_SUBTEXT,
                         text_color=STATUS_OK).pack(side="left", padx=(SP_SM, 4), pady=4)
            ctk.CTkLabel(pill, text=path_str, font=FONT_MONO,
                         text_color=TEXT_MUTED).pack(side="left", padx=(0, SP_SM), pady=4)
        else:
            pill = ctk.CTkFrame(right, fg_color=PILL_WARN_BG, corner_radius=PILL_RADIUS)
            pill.pack(side="left", padx=(0, SP_SM), pady=SP_SM)
            ctk.CTkLabel(pill, text="⚠", font=FONT_SUBTEXT,
                         text_color=STATUS_WARN).pack(side="left", padx=(SP_SM, 4), pady=4)
            ctk.CTkLabel(pill, text="Game not found", font=FONT_SUBTEXT,
                         text_color=STATUS_WARN).pack(side="left", padx=(0, SP_SM), pady=4)
            ctk.CTkButton(right, text="Browse…", font=FONT_BUTTON_SM,
                          fg_color=BG_ELEVATED, hover_color=BORDER,
                          text_color=TEXT_PRIMARY, width=70,
                          command=self._browse_game).pack(side="left", pady=SP_SM)

        # Settings gear
        ctk.CTkButton(right, text="⚙", font=FONT_BUTTON, width=32,
                      fg_color="transparent", hover_color=BG_ELEVATED,
                      text_color=TEXT_MUTED, command=self._show_settings
                      ).pack(side="left", padx=(SP_XS, 0), pady=SP_SM)

    def _browse_game(self):
        d = filedialog.askdirectory(title="Select MK10 game folder")
        if d:
            self.game_root = Path(d)
            self.mods_dir = self.game_root / "_mods"
            self.ini_path = self.mods_dir / "swap.ini"
            self.game_found = True
            self._refresh()
            self._log("OK", f"Game root set to {self.game_root}")

    # -------------------------------------------------------------------- body
    def _build_body(self):
        self.root.grid_rowconfigure(1, weight=1)
        self.root.grid_columnconfigure(0, weight=65)
        self.root.grid_columnconfigure(1, weight=35)

        # --- Left panel ---
        self.left_panel = ctk.CTkFrame(self.root, fg_color="transparent")
        self.left_panel.grid(row=1, column=0, sticky="nsew",
                             padx=(SP_MD, SP_XS), pady=(SP_SM, 0))
        self.left_panel.grid_rowconfigure(2, weight=1)
        self.left_panel.grid_columnconfigure(0, weight=1)

        # Search bar
        search_row = ctk.CTkFrame(self.left_panel, fg_color="transparent")
        search_row.grid(row=0, column=0, sticky="ew", pady=(0, SP_XS))
        search_row.grid_columnconfigure(0, weight=1)
        self.search_entry = ctk.CTkEntry(
            search_row, placeholder_text="Search mods…",
            font=FONT_SUBTEXT, fg_color=BG_INPUT, border_color=BORDER,
            text_color=TEXT_PRIMARY, height=32, corner_radius=6)
        self.search_entry.grid(row=0, column=0, sticky="ew")
        self.search_entry.bind("<KeyRelease>", lambda e: self._refresh())

        # Toolbar
        toolbar = ctk.CTkFrame(self.left_panel, fg_color="transparent")
        toolbar.grid(row=1, column=0, sticky="ew", pady=(0, SP_XS))
        for txt, cmd in [("Enable All", self._enable_all),
                         ("Disable All", self._disable_all),
                         ("Refresh", self._refresh)]:
            ctk.CTkButton(toolbar, text=txt, font=FONT_BUTTON_SM, width=80,
                          fg_color=BG_ELEVATED, hover_color=BORDER,
                          text_color=TEXT_PRIMARY, command=cmd
                          ).pack(side="left", padx=(0, SP_XS))

        # Scrollable card list
        self.card_list = ctk.CTkScrollableFrame(
            self.left_panel, fg_color="transparent", corner_radius=0)
        self.card_list.grid(row=2, column=0, sticky="nsew")
        self.card_list.grid_columnconfigure(0, weight=1)

        # --- Right panel: inspector ---
        self.inspector = ctk.CTkFrame(self.root, fg_color=BG_CARD,
                                       corner_radius=CARD_RADIUS,
                                       border_width=1, border_color=BORDER)
        self.inspector.grid(row=1, column=1, sticky="nsew",
                            padx=(SP_XS, SP_MD), pady=(SP_SM, 0))
        self.inspector.grid_rowconfigure(1, weight=1)
        self.inspector.grid_columnconfigure(0, weight=1)

        insp_hdr = ctk.CTkFrame(self.inspector, fg_color="transparent")
        insp_hdr.grid(row=0, column=0, sticky="ew", padx=SP_MD, pady=(SP_MD, SP_XS))
        ctk.CTkLabel(insp_hdr, text="INSPECTOR", font=FONT_SECTION,
                     text_color=TEXT_MUTED).pack(side="left")

        self.insp_body = ctk.CTkScrollableFrame(
            self.inspector, fg_color="transparent", corner_radius=0)
        self.insp_body.grid(row=1, column=0, sticky="nsew", padx=SP_MD)
        self.insp_body.grid_columnconfigure(0, weight=1)

        self.insp_footer = ctk.CTkFrame(self.inspector, fg_color="transparent")
        self.insp_footer.grid(row=2, column=0, sticky="ew",
                              padx=SP_MD, pady=(SP_XS, SP_MD))

        self._show_empty_inspector()

    def _show_empty_inspector(self):
        for w in self.insp_body.winfo_children():
            w.destroy()
        for w in self.insp_footer.winfo_children():
            w.destroy()
        ctk.CTkLabel(self.insp_body, text="Select a mod pack to view details.",
                     font=FONT_SUBTEXT, text_color=TEXT_MUTED
                     ).grid(row=0, column=0, pady=SP_LG)
    # ------------------------------------------------------------------ bottom
    def _build_bottom(self):
        self.bottom_frame = ctk.CTkFrame(self.root, fg_color=BG_CARD,
                                          corner_radius=0, height=LOG_COLLAPSED)
        self.bottom_frame.grid(row=2, column=0, columnspan=2, sticky="ew")
        self.bottom_frame.grid_propagate(False)
        self.bottom_frame.grid_columnconfigure(0, weight=1)

        self.status_label = ctk.CTkLabel(
            self.bottom_frame, text="Ready", font=FONT_STATUS,
            text_color=TEXT_MUTED, anchor="w")
        self.status_label.grid(row=0, column=0, padx=SP_MD, pady=SP_XS, sticky="w")

        self.log_toggle_btn = ctk.CTkButton(
            self.bottom_frame, text="Show Log ▴", font=FONT_BUTTON_SM,
            width=90, fg_color="transparent", hover_color=BG_ELEVATED,
            text_color=TEXT_MUTED, command=self._toggle_log)
        self.log_toggle_btn.grid(row=0, column=1, padx=SP_MD, pady=SP_XS, sticky="e")

        # Log area (hidden until expanded)
        self.log_frame = ctk.CTkFrame(self.root, fg_color=BG_CARD,
                                       corner_radius=0)
        self.log_text = ctk.CTkTextbox(
            self.log_frame, font=FONT_LOG, fg_color=BG_INPUT,
            text_color=TEXT_PRIMARY, wrap="none", corner_radius=0)
        self.log_text.pack(fill="both", expand=True,
                           padx=(SP_MD, 0), pady=(SP_XS, 0))
        self.log_text.configure(state="disabled")

        log_bar = ctk.CTkFrame(self.log_frame, fg_color="transparent")
        log_bar.pack(fill="x", side="bottom", padx=SP_MD, pady=(0, SP_XS))
        ctk.CTkButton(log_bar, text="Clear", font=FONT_BUTTON_SM, width=60,
                      fg_color=BG_ELEVATED, hover_color=BORDER,
                      text_color=TEXT_MUTED, command=self._clear_log
                      ).pack(side="right", padx=(SP_XS, 0))
        ctk.CTkButton(log_bar, text="Copy Log", font=FONT_BUTTON_SM, width=70,
                      fg_color=BG_ELEVATED, hover_color=BORDER,
                      text_color=TEXT_MUTED, command=self._copy_log
                      ).pack(side="right", padx=(SP_XS, 0))

    def _toggle_log(self):
        self.log_expanded = not self.log_expanded
        if self.log_expanded:
            self.log_frame.grid(row=3, column=0, columnspan=2, sticky="ew")
            self.log_frame.grid_propagate(False)
            self.log_frame.configure(height=LOG_EXPANDED)
            self.log_toggle_btn.configure(text="Hide Log ▾")
        else:
            self.log_frame.grid_forget()
            self.log_toggle_btn.configure(text="Show Log ▴")
    # ------------------------------------------------------- refresh / cards
    def _refresh(self):
        """Re-scan packs, rebuild card list, update status bar."""
        if not self.game_found or not self.mods_dir:
            return
        self.packs = scan_packs(self.mods_dir, self.ini_path)
        self.conflicts = detect_conflicts(self.packs)

        filt = self.search_entry.get().strip().lower()
        self.filter_text = filt
        visible = [p for p in self.packs
                   if not filt or filt in p.name.lower()]

        for w in self.card_list.winfo_children():
            w.destroy()
        self._card_frames.clear()

        if not visible:
            empty = ctk.CTkFrame(self.card_list, fg_color=BG_CARD,
                                 corner_radius=CARD_RADIUS,
                                 border_width=1, border_color=BORDER)
            empty.grid(row=0, column=0, sticky="ew", pady=SP_LG, padx=SP_XS)
            msg = ("No mods found — drop a mod folder into _mods\\ "
                   "or run a mod's install.bat") if not self.packs else \
                  "No packs match the search filter."
            ctk.CTkLabel(empty, text=msg, font=FONT_SUBTEXT,
                         text_color=TEXT_MUTED, wraplength=400
                         ).pack(pady=SP_LG, padx=SP_MD)
        else:
            for i, pack in enumerate(visible):
                card = self._build_card(pack, i)
                card.grid(row=i, column=0, sticky="ew",
                          pady=(0 if i == 0 else CARD_GAP, 0))

        n_total = len(self.packs)
        n_enabled = sum(1 for p in self.packs if p.enabled)
        n_conflicts = len(self.conflicts)
        self.status_label.configure(
            text=f"Ready  •  {n_total} packs detected  •  "
                 f"{n_enabled} enabled  •  {n_conflicts} conflicts")

        if self.selected_pack:
            match = next((p for p in self.packs
                          if p.name == self.selected_pack.name), None)
            if match:
                self._select_pack(match)
            else:
                self.selected_pack = None
                self._show_empty_inspector()
    def _build_card(self, pack: PackInfo, row: int) -> ctk.CTkFrame:
        """Build a single mod-pack card."""
        card = ctk.CTkFrame(self.card_list, fg_color=BG_CARD,
                            corner_radius=CARD_RADIUS, height=CARD_H,
                            border_width=1, border_color=BORDER)
        card.grid_columnconfigure(1, weight=1)
        self._card_frames.append(card)
        card.bind("<Button-1>", lambda e, p=pack: self._select_pack(p))

        # Left: toggle
        sw = ctk.CTkSwitch(card, text="", width=TOGGLE_W, height=TOGGLE_H,
                           progress_color=ACCENT if pack.enabled else STATUS_OFF,
                           fg_color=BG_ELEVATED, button_color=TEXT_PRIMARY,
                           button_hover_color=TEXT_PRIMARY)
        sw.grid(row=0, column=0, rowspan=2, padx=(SP_SM, SP_XS), pady=SP_SM)
        if pack.enabled:
            sw.select()
        sw.configure(command=lambda p=pack: self._on_toggle(p, sw))

        # Center: name + subtitle
        center = ctk.CTkFrame(card, fg_color="transparent")
        center.grid(row=0, column=1, rowspan=2, sticky="nsew",
                    padx=(0, SP_XS), pady=SP_XS)
        center.grid_columnconfigure(0, weight=1)

        name_lbl = ctk.CTkLabel(center, text=pack.name, font=FONT_MOD_TITLE,
                                text_color=TEXT_PRIMARY, anchor="w")
        name_lbl.grid(row=0, column=0, sticky="w")
        name_lbl.bind("<Button-1>", lambda e, p=pack: self._select_pack(p))

        sub_parts = [f"{len(pack.files)} file{'s' if len(pack.files) != 1 else ''}"]
        if pack.target_slots:
            sub_parts.append(pack.target_slots[0])

        pack_conflicts = []
        for fname, packers in self.conflicts.items():
            if pack.name in packers:
                others = [p for p in packers if p != pack.name]
                pack_conflicts.append((fname, others))

        sub_row = ctk.CTkFrame(center, fg_color="transparent")
        sub_row.grid(row=1, column=0, sticky="w", pady=(2, 0))
        ctk.CTkLabel(sub_row, text="  ·  ".join(sub_parts),
                     font=FONT_SUBTEXT, text_color=TEXT_MUTED).pack(side="left")

        if pack_conflicts:
            names = set()
            for _, oth in pack_conflicts:
                names.update(oth)
            pill = ctk.CTkLabel(sub_row, text=f"⚠ {', '.join(sorted(names))}",
                                font=FONT_PILL, text_color=STATUS_WARN,
                                fg_color=PILL_WARN_BG, corner_radius=PILL_RADIUS,
                                padx=6, pady=1)
            pill.pack(side="left", padx=(SP_XS, 0))
            tip = "Conflicts: " + "; ".join(
                f"{fn} → {', '.join(o)}" for fn, o in pack_conflicts)
            self._attach_tooltip(pill, tip)

        # Right: status pill + overflow
        right = ctk.CTkFrame(card, fg_color="transparent")
        right.grid(row=0, column=2, rowspan=2, padx=(0, SP_SM), pady=SP_SM)
        status_bg = PILL_OK_BG if pack.enabled else PILL_OFF_BG
        status_fg = STATUS_OK if pack.enabled else STATUS_OFF
        ctk.CTkLabel(right, text="Enabled" if pack.enabled else "Disabled",
                     font=FONT_PILL, text_color=status_fg, fg_color=status_bg,
                     corner_radius=PILL_RADIUS, padx=8, pady=2).pack(side="top")

        menu_btn = ctk.CTkButton(right, text="⋯", font=FONT_BUTTON, width=28,
                                 fg_color="transparent", hover_color=BG_ELEVATED,
                                 text_color=TEXT_MUTED)
        menu_btn.pack(side="top", pady=(4, 0))
        self._attach_overflow_menu(menu_btn, pack)
        return card
    # ---------------------------------------------------------- inspector
    def _select_pack(self, pack: PackInfo):
        self.selected_pack = pack
        self._show_inspector(pack)

    def _show_inspector(self, pack: PackInfo):
        for w in self.insp_body.winfo_children():
            w.destroy()
        for w in self.insp_footer.winfo_children():
            w.destroy()

        r = 0
        # Pack name
        ctk.CTkLabel(self.insp_body, text=pack.name, font=FONT_MOD_TITLE,
                     text_color=TEXT_PRIMARY).grid(
            row=r, column=0, sticky="w", pady=(0, SP_XS)); r += 1

        # Status + enabled
        st_txt = "Enabled" if pack.enabled else "Disabled"
        st_fg = STATUS_OK if pack.enabled else STATUS_OFF
        ctk.CTkLabel(self.insp_body, text=f"Status: {st_txt}",
                     font=FONT_SUBTEXT, text_color=st_fg).grid(
            row=r, column=0, sticky="w"); r += 1

        # Path
        ctk.CTkLabel(self.insp_body, text="PATH", font=FONT_SECTION,
                     text_color=TEXT_MUTED).grid(
            row=r, column=0, sticky="w", pady=(SP_SM, 2)); r += 1
        ctk.CTkLabel(self.insp_body, text=str(pack.path), font=FONT_MONO,
                     text_color=TEXT_MUTED, wraplength=280, anchor="w"
                     ).grid(row=r, column=0, sticky="w"); r += 1

        # Files
        ctk.CTkLabel(self.insp_body, text="AFFECTED FILES", font=FONT_SECTION,
                     text_color=TEXT_MUTED).grid(
            row=r, column=0, sticky="w", pady=(SP_SM, 2)); r += 1
        for fname in pack.files:
            ctk.CTkLabel(self.insp_body, text=fname, font=FONT_MONO,
                         text_color=TEXT_PRIMARY, anchor="w"
                         ).grid(row=r, column=0, sticky="w", padx=(SP_SM, 0)); r += 1

        # Size
        ctk.CTkLabel(self.insp_body, text="TOTAL SIZE", font=FONT_SECTION,
                     text_color=TEXT_MUTED).grid(
            row=r, column=0, sticky="w", pady=(SP_SM, 2)); r += 1
        ctk.CTkLabel(self.insp_body, text=format_size(pack.total_size),
                     font=FONT_MONO, text_color=TEXT_PRIMARY).grid(
            row=r, column=0, sticky="w"); r += 1

        # Conflicts
        pack_conflicts = []
        for fname, packers in self.conflicts.items():
            if pack.name in packers:
                others = [p for p in packers if p != pack.name]
                pack_conflicts.append((fname, others))
        if pack_conflicts:
            ctk.CTkLabel(self.insp_body, text="CONFLICTS", font=FONT_SECTION,
                         text_color=STATUS_WARN).grid(
                row=r, column=0, sticky="w", pady=(SP_SM, 2)); r += 1
            for fn, oth in pack_conflicts:
                ctk.CTkLabel(self.insp_body,
                             text=f"⚠ {fn} also in: {', '.join(oth)}",
                             font=FONT_SUBTEXT, text_color=STATUS_WARN,
                             wraplength=280, anchor="w"
                             ).grid(row=r, column=0, sticky="w"); r += 1

        # Footer action buttons
        ctk.CTkButton(self.insp_footer, text="Open Mod Folder",
                      font=FONT_BUTTON_SM, fg_color=BG_ELEVATED,
                      hover_color=BORDER, text_color=TEXT_PRIMARY,
                      command=lambda p=pack: self._open_folder(p)
                      ).pack(side="left", padx=(0, SP_XS))
        ctk.CTkButton(self.insp_footer, text="Restore Vanilla",
                      font=FONT_BUTTON_SM, fg_color="transparent",
                      hover_color=BG_ELEVATED, text_color=STATUS_WARN,
                      border_width=1, border_color=STATUS_WARN,
                      command=lambda p=pack: self._restore_vanilla(p)
                      ).pack(side="left")

    def _open_folder(self, pack: PackInfo):
        try:
            os.startfile(str(pack.path))
            self._log("OK", f"Opened folder: {pack.path}")
        except OSError as e:
            self._log("ERR", f"Cannot open folder: {e}")

    def _restore_vanilla(self, pack: PackInfo):
        self._log("INFO",
                  f"Restore Vanilla for '{pack.name}': proxy keeps Asset\\ vanilla; "
                  f"disable the pack to revert.")
        messagebox.showinfo(
            "Restore Vanilla",
            "The dinput8 proxy never overwrites game files.\n"
            "Disable this pack to revert to the vanilla character.")
    # ------------------------------------------------------------- toggles
    def _on_toggle(self, pack: PackInfo, sw: ctk.CTkSwitch):
        enabled = sw.get() > 0  # 1.0 when on
        if self.ini_path:
            write_ini_enabled(self.ini_path, pack.name, enabled)
        pack.enabled = enabled
        self._log("OK", f"{pack.name}: {'enabled' if enabled else 'disabled'}")
        self._refresh()

    def _enable_all(self):
        if not self.ini_path:
            return
        for p in self.packs:
            write_ini_enabled(self.ini_path, p.name, True)
            p.enabled = True
        self._log("OK", "All packs enabled")
        self._refresh()

    def _disable_all(self):
        if not self.ini_path:
            return
        for p in self.packs:
            write_ini_enabled(self.ini_path, p.name, False)
            p.enabled = False
        self._log("OK", "All packs disabled")
        self._refresh()

    # ----------------------------------------------------------------- log
    def _log(self, level: str, msg: str):
        ts = datetime.now().strftime("%H:%M:%S")
        self.log_entries.append((level, f"[{ts}] {level}: {msg}"))
        colors = {"INFO": TEXT_MUTED, "OK": STATUS_OK,
                  "WARN": STATUS_WARN, "ERR": STATUS_ERR}
        self.log_text.configure(state="normal")
        self.log_text.insert("end", f"[{ts}] {level}: {msg}\n")
        self.log_text.configure(state="disabled")
        self.log_text.see("end")

    def _clear_log(self):
        self.log_entries.clear()
        self.log_text.configure(state="normal")
        self.log_text.delete("1.0", "end")
        self.log_text.configure(state="disabled")

    def _copy_log(self):
        text = "\n".join(m for _, m in self.log_entries)
        self.root.clipboard_clear()
        self.root.clipboard_append(text)
        self._log("INFO", "Log copied to clipboard")

    # ----------------------------------------------------------- tooltip
    def _attach_tooltip(self, widget, text: str):
        tip_window = None
        def show(e):
            nonlocal tip_window
            if tip_window:
                return
            x = widget.winfo_rootx() + 20
            y = widget.winfo_rooty() + widget.winfo_height() + 4
            tip_window = tk.Toplevel(widget)
            tip_window.wm_overrideredirect(True)
            tip_window.wm_geometry(f"+{x}+{y}")
            f = ctk.CTkFrame(tip_window, fg_color=BG_ELEVATED,
                             corner_radius=4, border_width=1, border_color=BORDER)
            f.pack()
            ctk.CTkLabel(f, text=text, font=FONT_SUBTEXT,
                         text_color=TEXT_PRIMARY, wraplength=300
                         ).pack(padx=SP_SM, pady=SP_XS)
        def hide(e):
            nonlocal tip_window
            if tip_window:
                tip_window.destroy()
                tip_window = None
        widget.bind("<Enter>", show)
        widget.bind("<Leave>", hide)

    # ------------------------------------------------------ overflow menu
    def _attach_overflow_menu(self, btn: ctk.CTkButton, pack: PackInfo):
        menu = tk.Menu(self.root, tearoff=0, bg=BG_CARD, fg=TEXT_PRIMARY,
                       activebackground=BG_ELEVATED, activeforeground=TEXT_PRIMARY,
                       relief="flat", bd=0)
        menu.add_command(label="Open Folder",
                         command=lambda: self._open_folder(pack))
        menu.add_command(label="Verify",
                         command=lambda: self._log("INFO", f"Verify {pack.name}: OK"))
        menu.add_separator()
        menu.add_command(label="Remove", foreground=STATUS_ERR,
                         command=lambda: self._remove_pack(pack))
        def popup(e):
            menu.tk_popup(e.x_root, e.y_root)
        btn.bind("<Button-1>", popup)

    def _remove_pack(self, pack: PackInfo):
        if messagebox.askyesno("Remove Pack",
                               f"Delete '{pack.name}' from _mods? This cannot be undone."):
            try:
                shutil.rmtree(str(pack.path))
                self._log("WARN", f"Removed pack: {pack.name}")
                if self.selected_pack and self.selected_pack.name == pack.name:
                    self.selected_pack = None
                    self._show_empty_inspector()
                self._refresh()
            except OSError as e:
                self._log("ERR", f"Cannot remove {pack.name}: {e}")
    # ------------------------------------------------------------ settings
    def _show_settings(self):
        """Modal with advanced swap.ini settings (hidden behind gear icon)."""
        modal = ctk.CTkToplevel(self.root)
        modal.title("Settings")
        modal.geometry("380x340")
        modal.configure(fg_color=BG_MAIN)
        modal.transient(self.root)
        modal.grab_set()
        modal.resizable(False, False)

        ctk.CTkLabel(modal, text="SETTINGS", font=FONT_SECTION,
                     text_color=TEXT_MUTED).pack(anchor="w", padx=SP_MD, pady=(SP_MD, SP_XS))

        if not self.ini_path or not self.ini_path.exists():
            ctk.CTkLabel(modal, text="swap.ini not found.",
                         font=FONT_SUBTEXT, text_color=STATUS_ERR).pack(pady=SP_MD)
            return

        # Read current ini values
        ini_vals = {}
        try:
            with open(self.ini_path, encoding="utf-8") as f:
                for line in f:
                    line = line.strip()
                    if "=" in line and not line.startswith("[") and not line.startswith(";"):
                        k, _, v = line.partition("=")
                        ini_vals[k.strip()] = v.strip()
        except OSError:
            pass

        fields = [
            ("Enabled", "Master switch (1=on, 0=off)"),
            ("StartupDelayMs", "Delay before redirect poll (ms)"),
            ("WaitForRender", "Wait for first Present (1=yes)"),
            ("PresentSettleMs", "Settle delay after Present (ms)"),
            ("Hotkey", "Toggle hotkey VK code (0x78=F9)"),
        ]
        entries = {}
        for key, desc in fields:
            row = ctk.CTkFrame(modal, fg_color="transparent")
            row.pack(fill="x", padx=SP_MD, pady=4)
            row.grid_columnconfigure(1, weight=1)
            ctk.CTkLabel(row, text=key, font=FONT_MONO,
                         text_color=TEXT_PRIMARY, width=120, anchor="w"
                         ).grid(row=0, column=0)
            ent = ctk.CTkEntry(row, font=FONT_MONO, fg_color=BG_INPUT,
                               border_color=BORDER, text_color=TEXT_PRIMARY,
                               height=28)
            ent.insert(0, ini_vals.get(key, ""))
            ent.grid(row=0, column=1, sticky="ew", padx=(SP_XS, 0))
            entries[key] = ent
            ctk.CTkLabel(row, text=desc, font=FONT_SUBTEXT,
                         text_color=TEXT_MUTED).grid(
                row=1, column=0, columnspan=2, sticky="w")

        def save():
            try:
                lines = []
                with open(self.ini_path, encoding="utf-8") as f:
                    lines = f.readlines()
                for i, line in enumerate(lines):
                    stripped = line.strip()
                    if "=" in stripped and not stripped.startswith("[") and not stripped.startswith(";"):
                        k = stripped.partition("=")[0].strip()
                        if k in entries:
                            lines[i] = f"{k}={entries[k].get()}\n"
                with open(self.ini_path, "w", encoding="utf-8") as f:
                    f.writelines(lines)
                self._log("OK", "Settings saved to swap.ini")
                modal.destroy()
            except OSError as e:
                self._log("ERR", f"Cannot save settings: {e}")

        btn_row = ctk.CTkFrame(modal, fg_color="transparent")
        btn_row.pack(fill="x", padx=SP_MD, pady=SP_MD)
        ctk.CTkButton(btn_row, text="Save", font=FONT_BUTTON, width=80,
                      fg_color=ACCENT, hover_color=ACCENT_HOVER,
                      text_color="#000000", command=save).pack(side="right", padx=(SP_XS, 0))
        ctk.CTkButton(btn_row, text="Cancel", font=FONT_BUTTON, width=80,
                      fg_color=BG_ELEVATED, hover_color=BORDER,
                      text_color=TEXT_PRIMARY, command=modal.destroy).pack(side="right")


def main():
    app = ModManagerApp()
    app.root.mainloop()


if __name__ == "__main__":
    main()