package top.ozaoza.remoe.input

/**
 * A user-definable shortcut button: a label plus the ordered key sequence to press.
 *
 * [keys] are pressed in order and released in reverse, so `[Ctrl, C]` becomes Ctrl+C while
 * `[Win, Shift, S]` becomes the screenshot chord. A single key (Esc, Enter, an arrow, ...) is just a
 * one-element list.
 */
data class KeyShortcut(
    val label: String,
    val keys: List<ShortcutKey>,
) {
    data class ShortcutKey(val scanCode: Int, val extended: Boolean = false)

    val isChord: Boolean get() = keys.size > 1

    /** Serialises the shortcut to the compact `label|scan[:ext],scan[:ext]` storage form. */
    fun encode(): String = buildString {
        append(label.replace('|', '/').replace(',', ' '))
        append('|')
        keys.forEachIndexed { index, key ->
            if (index > 0) append(',')
            append(key.scanCode)
            if (key.extended) append(":e")
        }
    }

    companion object {
        private val LEFT_CTRL = ShortcutKey(0x1D)
        private val LEFT_SHIFT = ShortcutKey(0x2A)
        private val LEFT_ALT = ShortcutKey(0x38)
        private val LEFT_WIN = ShortcutKey(0x5B, extended = true)

        /** Shortcuts offered the first time the panel is opened. */
        val DEFAULTS: List<KeyShortcut> = listOf(
            KeyShortcut("复制 Ctrl+C", listOf(LEFT_CTRL, ShortcutKey(0x2E))),
            KeyShortcut("粘贴 Ctrl+V", listOf(LEFT_CTRL, ShortcutKey(0x2F))),
            KeyShortcut("剪切 Ctrl+X", listOf(LEFT_CTRL, ShortcutKey(0x2D))),
            KeyShortcut("全选 Ctrl+A", listOf(LEFT_CTRL, ShortcutKey(0x1E))),
            KeyShortcut("撤销 Ctrl+Z", listOf(LEFT_CTRL, ShortcutKey(0x2C))),
            KeyShortcut("保存 Ctrl+S", listOf(LEFT_CTRL, ShortcutKey(0x1F))),
            KeyShortcut("Alt+Tab", listOf(LEFT_ALT, ShortcutKey(0x0F))),
            KeyShortcut("Win", listOf(LEFT_WIN)),
            KeyShortcut("截图 Win+Shift+S", listOf(LEFT_WIN, LEFT_SHIFT, ShortcutKey(0x1F))),
            /**
             * Lock the PC from the phone. 0x26 is the Set-1 scan code for 'L'.
             */
            KeyShortcut("锁屏 Win+L", listOf(LEFT_WIN, ShortcutKey(0x26))),
            KeyShortcut("Esc", listOf(ShortcutKey(0x01))),
            KeyShortcut("Enter", listOf(ShortcutKey(0x1C))),
            KeyShortcut("Tab", listOf(ShortcutKey(0x0F))),
            KeyShortcut("Backspace", listOf(ShortcutKey(0x0E))),
            KeyShortcut("Del", listOf(ShortcutKey(0x53, extended = true))),
            KeyShortcut("↑", listOf(ShortcutKey(0x48, extended = true))),
            KeyShortcut("↓", listOf(ShortcutKey(0x50, extended = true))),
            KeyShortcut("←", listOf(ShortcutKey(0x4B, extended = true))),
            KeyShortcut("→", listOf(ShortcutKey(0x4D, extended = true))),
        )

        /** Parses one stored line; returns null when the line is malformed. */
        fun decode(line: String): KeyShortcut? {            val separator = line.indexOf('|')
            if (separator <= 0) return null
            val label = line.substring(0, separator)
            val keys = line.substring(separator + 1).split(',').mapNotNull { token ->
                val trimmed = token.trim()
                if (trimmed.isEmpty()) return@mapNotNull null
                val extended = trimmed.endsWith(":e")
                val number = trimmed.removeSuffix(":e").toIntOrNull() ?: return null
                if (number !in 1..0xFF) return null
                ShortcutKey(number, extended)
            }
            if (keys.isEmpty()) return null
            return KeyShortcut(label, keys)
        }

        /** A key the shortcut editor can bind as the chord's "main" key. */
        data class PickableKey(val label: String, val key: ShortcutKey)

        private fun letters(): List<PickableKey> {
            // Physical positions of A..Z on a US keyboard.
            val scancodes = intArrayOf(
                0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
            )
            return scancodes.mapIndexed { index, code ->
                PickableKey(('A' + index).toString(), ShortcutKey(code))
            }
        }

        private fun digits(): List<PickableKey> {
            val scancodes = intArrayOf(0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B)
            return scancodes.mapIndexed { index, code ->
                PickableKey(((index + 1) % 10).toString(), ShortcutKey(code))
            }
        }

        private fun functionKeys(): List<PickableKey> {
            val scancodes = intArrayOf(
                0x3B, 0x3C, 0x3D, 0x3E, 0x44, 0x57, 0x58, 0x64, 0x65, 0x66, 0x67, 0x68,
            )
            return scancodes.mapIndexed { index, code -> PickableKey("F${index + 1}", ShortcutKey(code)) }
        }

        /** Keys offered in the shortcut editor's picker, in a sensible order. */
        val PICKABLE_KEYS: List<PickableKey> = buildList {
            addAll(letters())
            addAll(digits())
            add(PickableKey("Esc", ShortcutKey(0x01)))
            add(PickableKey("Tab", ShortcutKey(0x0F)))
            add(PickableKey("Enter", ShortcutKey(0x1C)))
            add(PickableKey("Space", ShortcutKey(0x39)))
            add(PickableKey("Backspace", ShortcutKey(0x0E)))
            add(PickableKey("Del", ShortcutKey(0x53, extended = true)))
            add(PickableKey("Ins", ShortcutKey(0x52, extended = true)))
            add(PickableKey("Home", ShortcutKey(0x47, extended = true)))
            add(PickableKey("End", ShortcutKey(0x4F, extended = true)))
            add(PickableKey("PgUp", ShortcutKey(0x49, extended = true)))
            add(PickableKey("PgDn", ShortcutKey(0x51, extended = true)))
            add(PickableKey("↑", ShortcutKey(0x48, extended = true)))
            add(PickableKey("↓", ShortcutKey(0x50, extended = true)))
            add(PickableKey("←", ShortcutKey(0x4B, extended = true)))
            add(PickableKey("→", ShortcutKey(0x4D, extended = true)))
            add(PickableKey("-", ShortcutKey(0x0C)))
            add(PickableKey("=", ShortcutKey(0x0D)))
            add(PickableKey("[", ShortcutKey(0x1A)))
            add(PickableKey("]", ShortcutKey(0x1B)))
            add(PickableKey("\\", ShortcutKey(0x2B)))
            add(PickableKey(";", ShortcutKey(0x27)))
            add(PickableKey("'", ShortcutKey(0x28)))
            add(PickableKey("`", ShortcutKey(0x29)))
            add(PickableKey(",", ShortcutKey(0x33)))
            add(PickableKey(".", ShortcutKey(0x34)))
            add(PickableKey("/", ShortcutKey(0x35)))
            addAll(functionKeys())
        }

        /** Modifier scancodes exposed to the shortcut editor, in display order. */
        val PICKABLE_MODIFIERS: List<Pair<String, ShortcutKey>> = listOf(
            "Ctrl" to LEFT_CTRL,
            "Shift" to LEFT_SHIFT,
            "Alt" to LEFT_ALT,
            "Win" to LEFT_WIN,
        )
    }
}
