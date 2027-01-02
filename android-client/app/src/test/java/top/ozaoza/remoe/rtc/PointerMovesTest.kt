package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.RemoteInputEvent

class PointerMovesTest {
    private var busy = false
    private var posts = 0
    private val sent = mutableListOf<Int>()
    private val moves = PointerMoves({ busy }, { posts++ }, { sent.add(it.value1) })
    private fun move(x: Int) = moves.offer(RemoteInputEvent(InputType.MOUSE_MOVE, value1 = x))

    @Test fun leadingEdgeIsImmediateAndDragKeepsOnlyLatestPoint() {
        move(1); move(2); move(3)
        assertEquals(listOf(1), sent)
        assertEquals(1, posts)
        moves.onFrame()
        assertEquals(listOf(1, 3), sent)
        moves.onFrame()
        move(4)
        assertEquals(listOf(1, 3, 4), sent)
    }

    @Test fun flushBeforeButtonPreservesOrderAndDoesNotDuplicateCallbacks() {
        move(1); move(2)
        assertTrue(moves.flush())
        move(3)
        assertEquals(1, posts)
        assertEquals(listOf(1, 2), sent)
        moves.onFrame()
        assertEquals(listOf(1, 2, 3), sent)
    }

    @Test fun congestedChannelDrainsLatestOnlyAndCloseCancelsPendingMove() {
        busy = true
        move(1); moves.onFrame(); move(2)
        assertTrue(sent.isEmpty())
        busy = false
        moves.onFrame()
        move(3); moves.clear(); moves.onFrame()
        assertEquals(listOf(2), sent)
    }
}
