"""MKX Mod Manager — visual theme constants (MKX-inspired dark UI).

All colors, fonts, and spacing follow the spec:
  Background: #0F1115 (charcoal) / #171A21 (slate cards) / #262B36 (borders)
  Accent:     #E2A83B (ember gold) / #F0BC52 (hover)
  Status:     #34D399 (ok) / #6B7280 (off) / #F59E0B (warn) / #EF4444 (err)
  Spacing:    8px grid (8 / 12 / 16 / 24)
"""
# (no imports needed — pure constants)

# === Colors ===
BG_MAIN      = "#0F1115"   # Deep charcoal — main canvas
BG_CARD      = "#171A21"   # Elevated slate — cards / panels
BG_ELEVATED  = "#1E222B"   # Slightly lighter for nested / hover rows
BG_INPUT     = "#12151C"   # Search / input fields
BORDER       = "#262B36"   # Subtle 1 px border

ACCENT       = "#E2A83B"   # MKX Ember Gold — primary accent
ACCENT_HOVER = "#F0BC52"   # Gold hover
ACCENT_DIM   = "#8B6A28"   # Dimmed gold (inactive accent bg)

STATUS_OK    = "#34D399"   # Emerald — enabled / ready
STATUS_OFF   = "#6B7280"   # Muted gray — disabled / inactive
STATUS_WARN  = "#F59E0B"   # Amber — warning / conflict
STATUS_ERR   = "#EF4444"   # Crimson — error / missing file

TEXT_PRIMARY = "#F3F4F6"   # Main text
TEXT_MUTED   = "#9CA3AF"   # Subtext / secondary
TEXT_DIM     = "#6B7280"   # Very muted (section headers)

# Semi-transparent fills for pills (used as fg_color with alpha)
PILL_OK_BG   = "#1A3A2E"   # dark emerald tint
PILL_OFF_BG  = "#2A2D33"   # dark gray tint
PILL_WARN_BG = "#3A2E1A"   # dark amber tint
PILL_ERR_BG  = "#3A1A1A"   # dark crimson tint

# === Fonts (plain tuples — CTkFont requires a root window, so we defer) ===
FONT_TITLE     = ("Segoe UI", 19, "bold")
FONT_BADGE     = ("Segoe UI", 11)
FONT_SECTION   = ("Segoe UI", 11, "bold")
FONT_MOD_TITLE = ("Segoe UI", 14, "bold")
FONT_SUBTEXT   = ("Segoe UI", 12)
FONT_MONO      = ("Consolas", 11)
FONT_PILL      = ("Segoe UI", 10, "bold")
FONT_BUTTON    = ("Segoe UI", 12)
FONT_BUTTON_SM = ("Segoe UI", 11)
FONT_STATUS    = ("Segoe UI", 11)
FONT_LOG       = ("Consolas", 11)

# === Spacing (8 px grid) ===
SP_XS = 8
SP_SM = 12
SP_MD = 16
SP_LG = 24

# === Dimensions ===
HEADER_H       = 56
CARD_H         = 68
CARD_GAP       = 8
CARD_RADIUS    = 8
LOG_COLLAPSED  = 36
LOG_EXPANDED   = 140
WIN_MIN_W      = 900
WIN_MIN_H      = 600
PILL_RADIUS    = 999   # fully-rounded pill
TOGGLE_W       = 40
TOGGLE_H       = 20