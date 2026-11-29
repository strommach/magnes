-- Magnes (mag) default ergonomic runtime configuration.
-- Override or extend in ~/.config/mag/init.lua.

-- Ergonomic shell-pipe submenu under <Space>p (appears automatically in which-key).
mag.group("n", "<Space>p", "pipe")

mag.map("n", "<Space>ps", function()
    mag.pipe("sort")
end, "sort selection/line")

mag.map("n", "<Space>pu", function()
    mag.pipe("sort -u")
end, "sort unique")

mag.map("n", "<Space>pj", function()
    mag.pipe("jq .")
end, "format JSON (jq)")

mag.map("n", "<Space>pt", function()
    mag.pipe("sed 's/[[:space:]]*$//'")
end, "trim trailing spaces")

-- Useful built-in Lua commands.
mag.cmd("Sort", function(args)
    if args ~= "" then
        mag.pipe("sort " .. args)
    else
        mag.pipe("sort")
    end
end, "Sort current selection or line")

mag.cmd("Trim", function()
    mag.pipe("sed 's/[[:space:]]*$//'")
end, "Trim trailing whitespace in selection or line")

mag.cmd("Scratch", function(name)
    local title = (name ~= "" and name) or "*scratch*"
    mag.new_scratch(title)
    mag.notify("opened " .. title)
end, "Open a scratch buffer")

mag.cmd("BufInfo", function()
    local b = mag.buf()
    if not b then
        mag.notify("no active buffer", true)
        return
    end
    local cur = b:cursor()
    mag.notify(string.format(
        "#%d %s | %dL %dB | rev=%d | Ln %d, Col %d%s",
        b:id(),
        b:name(),
        b:line_count(),
        b:byte_len(),
        b:revision(),
        cur.line + 1,
        cur.col + 1,
        b:is_dirty() and " [+]" or ""
    ))
end, "Show current buffer metrics")

mag.cmd("Syntax", function()
    local info = mag.syntax_info()
    mag.notify(string.format(
        "syntax: lang=%s backend=%s (tree-sitter=%s)",
        info.lang or "none",
        info.backend or "none",
        info.treesitter_loaded and "yes" or "no"
    ))
end, "Show active syntax language and backend")
