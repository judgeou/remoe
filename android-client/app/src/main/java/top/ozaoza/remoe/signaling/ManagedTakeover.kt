package top.ozaoza.remoe.signaling

internal fun isManagedConnectionReplacement(code: Int, reason: String): Boolean =
    code == 4001 && reason == "Replaced by a newer connection"

/** Main-thread identity retained across automatic teardown, never across a new manual intent.
 * Keep only a key, not the renderer, transport or invite. */
internal class ReplacementOwner {
    private var key: Any? = null
    fun bind(value: Any) { key = value }
    fun matches(value: Any): Boolean = key === value
    fun clear() { key = null }
}
