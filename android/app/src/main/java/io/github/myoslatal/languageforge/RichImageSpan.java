package io.github.myoslatal.languageforge;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.drawable.Drawable;
import android.text.style.ReplacementSpan;

/**
 * Inline drawing whose metrics are part of the text line. The framework ImageSpan
 * with ALIGN_BASELINE can draw above the line ascent when the drawing is taller
 * than the font; a TextView is then allowed to clip the top of the image. This
 * ReplacementSpan expands the line's font metrics and draws the drawable against
 * the baseline, so tall/wide handwriting stays complete while retaining a natural
 * compact line.
 */
final class RichImageSpan extends ReplacementSpan {
    private final Drawable drawable;
    private final int width;
    private final int height;

    RichImageSpan(Drawable drawable, int width, int height) {
        this.drawable = drawable;
        this.width = Math.max(1, width);
        this.height = Math.max(1, height);
        drawable.setBounds(0, 0, this.width, this.height);
    }

    @Override public int getSize(Paint paint, CharSequence text, int start, int end,
                                 Paint.FontMetricsInt fm) {
        if (fm != null) {
            // Extend the line enough above the baseline for the full drawing. The
            // drawing's bottom sits on the baseline, so its top is at -height.
            fm.ascent = Math.min(fm.ascent, -height);
            fm.top = Math.min(fm.top, -height);
            fm.descent = Math.max(fm.descent, 0);
            fm.bottom = Math.max(fm.bottom, 0);
        }
        return width;
    }

    @Override public void draw(Canvas canvas, CharSequence text, int start, int end,
                               float x, int top, int baseline, int bottom, Paint paint) {
        int left = Math.round(x);
        int imageTop = baseline - height;
        drawable.setBounds(left, imageTop, left + width, baseline);
        drawable.draw(canvas);
    }
}
