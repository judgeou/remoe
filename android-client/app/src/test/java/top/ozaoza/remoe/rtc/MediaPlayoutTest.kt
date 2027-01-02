package top.ozaoza.remoe.rtc

import android.app.Application
import android.media.AudioAttributes
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class MediaPlayoutTest {
    @Test fun remoteSoundUsesMediaPolicyRatherThanVoiceCommunication() {
        val playback = remotePlaybackAttributes()
        assertEquals(AudioAttributes.USAGE_MEDIA, playback.usage)
        assertEquals(AudioAttributes.CONTENT_TYPE_MOVIE, playback.contentType)
    }
}
