package io.github.myoslatal.languageforge;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.BitmapDrawable;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextPaint;
import android.text.style.BackgroundColorSpan;
import android.text.style.CharacterStyle;
import android.text.style.LineBackgroundSpan;
import android.text.style.ClickableSpan;
import android.text.style.ForegroundColorSpan;
import android.text.style.ImageSpan;
import android.text.style.RelativeSizeSpan;
import android.text.style.StyleSpan;
import android.text.style.TypefaceSpan;
import android.text.style.UnderlineSpan;
import android.view.View;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** Resolves rich-text nodes against project vocabulary, fonts and resource registries. */
final class RichTextRenderer {
    interface AudioPlayer {
        void play(File file, long start, long end, String label);
    }

    private final Context context;
    private final File projectDirectory;
    private final String courseId;
    private final VocabularyStore vocabulary;
    private final FontStore fonts;
    private final ImageStore projectImages;
    private final ImageStore courseImages;
    private final AudioStore projectAudios;
    private final AudioStore courseAudios;
    private final AudioPlayer audioPlayer;

    RichTextRenderer(Context context, File projectDirectory, String courseId,
                     VocabularyStore vocabulary, FontStore fonts, AudioPlayer audioPlayer) {
        this.context = context;
        this.projectDirectory = projectDirectory;
        this.courseId = courseId == null ? "" : courseId;
        this.vocabulary = vocabulary;
        this.fonts = fonts;
        this.projectImages = new ImageStore(projectDirectory);
        this.courseImages = this.courseId.isEmpty() ? null
                : new ImageStore(projectDirectory, this.courseId);
        this.projectAudios = new AudioStore(projectDirectory);
        this.courseAudios = this.courseId.isEmpty() ? null
                : new AudioStore(projectDirectory, this.courseId);
        this.audioPlayer = audioPlayer;
    }

    SpannableStringBuilder render(String source) {
        SpannableStringBuilder out = new SpannableStringBuilder();
        append(out, RichText.parse(source), 1f);
        return out;
    }

    SpannableStringBuilder render(List<RichText.Node> nodes) {
        SpannableStringBuilder out = new SpannableStringBuilder();
        append(out, nodes, 1f);
        return out;
    }

    private void append(SpannableStringBuilder out, List<RichText.Node> nodes, float scale) {
        for (RichText.Node node : nodes) append(out, node, scale);
    }

    private void append(SpannableStringBuilder out, RichText.Node node, float scale) {
        if (node == null) return;
        switch (node.kind == null ? "" : node.kind) {
            case "text":
                out.append(node.text == null ? "" : node.text);
                return;
            case "break":
                out.append('\n');
                return;
            case "raw":
                out.append(node.text == null || node.text.isEmpty() ? node.raw : node.text);
                return;
            case "ref": {
                VocabularyEntry entry = findVocab(node.code);
                if (entry == null) {
                    // #<te> is the built-in gender-neutral "ta" fallback; a real
                    // vocabulary entry with code te always wins so conlang words are
                    // never replaced by a Chinese gloss.
                    out.append("te".equalsIgnoreCase(node.code == null ? "" : node.code.trim())
                            ? "他/她" : node.raw);
                } else {
                    appendWord(out, entry);
                }
                return;
            }
            case "word": {
                VocabularyEntry entry = findVocab(node.code);
                if (entry == null) out.append("〔词汇缺失：" + node.code + "〕");
                else appendWord(out, entry);
                return;
            }
            case "wordaudio": {
                VocabularyEntry entry = findVocab(node.code);
                if (entry == null) {
                    out.append("〔词汇缺失：" + node.code + "〕");
                } else {
                    if (VocabularyEntry.TYPE_IMAGE.equals(entry.type)) {
                        appendWord(out, entry);
                        out.append('\u2009');
                        appendAudio(out, entry.audio, 0, entry.audioDuration,
                                "🔊 发音", entry.audio.isEmpty());
                    } else {
                        appendAudio(out, entry.audio, 0, entry.audioDuration,
                                "🔊 " + vocabulary.displayName(entry), entry.audio.isEmpty());
                    }
                }
                return;
            }
            case "audio": {
                ProjectAudio audio = findAudio(node.code);
                if (audio == null) {
                    out.append("〔音频缺失：" + node.code + "〕");
                } else {
                    appendAudio(out, audio.file, 0, audio.duration,
                            "▶ " + (audio.name.isEmpty() ? audio.code : audio.name), false);
                }
                return;
            }
            case "image": {
                ProjectImage image = findImage(node.code);
                if (image == null) {
                    out.append("〔图片缺失：" + node.code + "〕");
                } else {
                    appendImage(out, image.file, image.code);
                }
                return;
            }
            case "style":
                appendStyle(out, node, scale);
                return;
            case "block":
                appendBlock(out, node, scale);
                return;
            case "table":
                appendTable(out, node, scale);
                return;
            default:
                out.append(node.raw);
        }
    }

    private void appendWord(SpannableStringBuilder out, VocabularyEntry entry) {
        if (VocabularyEntry.TYPE_IMAGE.equals(entry.type)) {
            Bitmap bitmap = MediaFiles.loadProjectImage(projectDirectory, entry.image);
            if (bitmap == null) {
                out.append("〔手写文字图片缺失〕");
            } else {
                appendBitmap(out, bitmap, 1.15f);
            }
        } else {
            out.append(vocabulary.displayName(entry));
        }
    }

    private void appendStyle(SpannableStringBuilder out, RichText.Node node, float scale) {
        int start = out.length();
        if (node.children.isEmpty()) {
            out.append(node.raw);
            return;
        }
        append(out, node.children, scale);
        int end = out.length();
        if (end <= start) return;
        String tag = node.name == null ? "" : node.name;
        if ("color".equals(tag) && !node.color.isEmpty()) {
            out.setSpan(new ForegroundColorSpan(parseColor(node.color)), start, end,
                    Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        } else if ("size".equals(tag)) {
            float value = Math.max(0.2f, Math.min(5f, node.number));
            if (Math.abs(value - 1f) > 0.001f) {
                out.setSpan(new RelativeSizeSpan(value), start, end,
                        Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        } else if ("font".equals(tag)) {
            Typeface typeface = typefaceFor(node.code);
            if (typeface != null) {
                out.setSpan(new TypefaceSpan(typeface), start, end,
                        Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            }
        } else if ("strong".equals(tag) || "b".equals(tag)) {
            out.setSpan(new StyleSpan(Typeface.BOLD), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        } else if ("i".equals(tag)) {
            out.setSpan(new StyleSpan(Typeface.ITALIC), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        } else if ("title".equals(tag)) {
            int level = Math.max(1, Math.min(6, (int) node.number));
            float factor = level == 1 ? 1.65f : level == 2 ? 1.45f : level == 3 ? 1.28f : 1.15f;
            out.setSpan(new RelativeSizeSpan(factor), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            out.setSpan(new StyleSpan(Typeface.BOLD), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        } else if ("underline".equals(tag)) {
            int color = parseColor(node.color);
            out.setSpan(new ColoredUnderlineSpan(color, start, end),
                    start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    private void appendBlock(SpannableStringBuilder out, RichText.Node node, float scale) {
        if (node.children.isEmpty()) {
            out.append(node.raw);
            return;
        }
        int start = out.length();
        int fill = parseColor(node.secondColor);
        if (fill != Color.TRANSPARENT) {
            out.append("▌");
            out.setSpan(new ForegroundColorSpan(parseColor(node.color)), start, out.length(),
                    Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
        int contentStart = out.length();
        append(out, node.children, scale);
        int end = out.length();
        if (fill != Color.TRANSPARENT && end > contentStart) {
            out.setSpan(new BackgroundColorSpan(fill), contentStart, end,
                    Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    private void appendTable(SpannableStringBuilder out, RichText.Node node, float scale) {
        if (node.table.isEmpty()) {
            out.append(node.raw);
            return;
        }
        for (int rowIndex = 0; rowIndex < node.table.size(); rowIndex++) {
            List<List<RichText.Node>> row = node.table.get(rowIndex);
            if (row.isEmpty()) continue;
            for (int col = 0; col < row.size(); col++) {
                if (col > 0) out.append("  │  ");
                append(out, row.get(col), scale);
            }
            if (rowIndex + 1 < node.table.size()) out.append('\n');
        }
    }

    private void appendImage(SpannableStringBuilder out, String relativePath, String label) {
        Bitmap bitmap = MediaFiles.loadProjectImage(projectDirectory, relativePath);
        if (bitmap == null) out.append("〔图片缺失：" + label + "〕");
        else appendBitmap(out, bitmap, 1.1f);
    }

    private void appendBitmap(SpannableStringBuilder out, Bitmap bitmap, float scale) {
        float density = context.getResources().getDisplayMetrics().density;
        int height = Math.max((int) (14 * density * scale), (int) (14 * density));
        int width = Math.max(height, bitmap.getWidth() * height / Math.max(1, bitmap.getHeight()));
        int start = out.length();
        out.append('\uFFFC');
        BitmapDrawable drawable = new BitmapDrawable(context.getResources(), bitmap);
        drawable.setBounds(0, 0, width, height);
        out.setSpan(new ImageSpan(drawable, ImageSpan.ALIGN_BASELINE), start, start + 1,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
    }

    private void appendAudio(SpannableStringBuilder out, String relativePath,
                             long startMs, long durationMs, String label, boolean missing) {
        if (missing || relativePath == null || relativePath.isEmpty()) {
            out.append("〔音频缺失：" + label + "〕");
            return;
        }
        int start = out.length();
        out.append(label);
        final File file = MediaFiles.resolveProjectFile(projectDirectory, relativePath);
        if (file == null || !file.isFile()) {
            out.append(" 〔文件缺失〕");
            return;
        }
        final long duration = Math.max(0, durationMs);
        out.setSpan(new ClickableSpan() {
            @Override public void onClick(View widget) {
                if (audioPlayer != null) audioPlayer.play(file, startMs, startMs + duration, label);
            }
            @Override public void updateDrawState(TextPaint ds) {
                ds.setColor(0xFF2F6FEB);
                ds.setUnderlineText(true);
            }
        }, start, out.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        if (duration > 0) {
            out.append(" ").append(formatDuration(duration));
        }
    }

    private VocabularyEntry findVocab(String code) {
        if (vocabulary == null || code == null) return null;
        VocabularyEntry found = TokenCodec.findByCode(vocabulary, code);
        if (found != null) return found;
        for (VocabularyEntry entry : vocabulary.entries) {
            if (entry.id.equals(code.trim())) return entry;
        }
        return null;
    }

    private ProjectImage findImage(String code) {
        ProjectImage found = findImage(projectImages, code);
        if (found == null && courseImages != null) found = findImage(courseImages, code);
        return found;
    }

    private static ProjectImage findImage(ImageStore store, String code) {
        if (store == null || code == null || code.trim().isEmpty()) return null;
        String value = code.trim();
        ProjectImage insensitive = null;
        for (ProjectImage image : store.images) {
            String candidate = image.code == null ? "" : image.code.trim();
            if (candidate.equals(value)) return image;
            if (candidate.equalsIgnoreCase(value)) insensitive = image;
        }
        return insensitive;
    }

    private ProjectAudio findAudio(String code) {
        ProjectAudio found = findAudio(projectAudios, code);
        if (found == null && courseAudios != null) found = findAudio(courseAudios, code);
        return found;
    }

    private static ProjectAudio findAudio(AudioStore store, String code) {
        if (store == null || code == null || code.trim().isEmpty()) return null;
        String value = code.trim();
        ProjectAudio insensitive = null;
        for (ProjectAudio audio : store.audios) {
            String candidate = audio.code == null ? "" : audio.code.trim();
            if (candidate.equals(value)) return audio;
            if (candidate.equalsIgnoreCase(value)) insensitive = audio;
        }
        return insensitive;
    }

    private Typeface typefaceFor(String code) {
        if (fonts == null || code == null) return null;
        ProjectFont font = fonts.findByCode(code);
        if (font == null) return null;
        File file = fonts.resolveFile(font.file);
        if (file == null || !file.isFile()) return null;
        try {
            return Typeface.createFromFile(file);
        } catch (Exception e) {
            return null;
        }
    }

    private int parseColor(String value) {
        String text = value == null ? "" : value.trim();
        if (text.startsWith("#")) text = text.substring(1);
        if (text.length() != 6 && text.length() != 8) return Color.TRANSPARENT;
        try {
            long color = Long.parseLong(text, 16);
            if (text.length() == 6) return 0xFF000000 | (int) color;
            return (int) color;
        } catch (Exception e) {
            return Color.TRANSPARENT;
        }
    }

    private static String formatDuration(long millis) {
        long seconds = Math.max(0, millis) / 1000;
        return String.format(Locale.ROOT, "%d:%02d", seconds / 60, seconds % 60);
    }

    /**
     * Draws the underline ourselves so the color is honored by every TextView implementation.
     * TextPaint.underlineColor is ignored in some Android text stacks, so a LineBackgroundSpan
     * is the reliable path; text color remains controlled by color/ForegroundColorSpan.
     */
    private static final class ColoredUnderlineSpan extends CharacterStyle
            implements LineBackgroundSpan {
        private final int color;
        private final int fallbackStart;
        private final int fallbackEnd;
        ColoredUnderlineSpan(int color, int spanStart, int spanEnd) {
            this.color = color;
            this.fallbackStart = spanStart;
            this.fallbackEnd = spanEnd;
        }

        @Override public void updateDrawState(TextPaint tp) {
            // The underline is drawn by drawBackground; do not let the platform draw a
            // second, text-colored underline.
        }

        @Override public void drawBackground(Canvas canvas, Paint paint,
                                             int left, int right, int top, int baseline,
                                             int bottom, CharSequence text, int start, int end,
                                             int lineNumber) {
            if (color == Color.TRANSPARENT) return;
            final int lineStart = Math.max(0, Math.min(start, text.length()));
            final int lineEnd = Math.max(lineStart, Math.min(end, text.length()));
            int ownStart = fallbackStart;
            int ownEnd = fallbackEnd;
            if (text instanceof android.text.Spanned) {
                android.text.Spanned spanned = (android.text.Spanned) text;
                int measuredStart = spanned.getSpanStart(this);
                int measuredEnd = spanned.getSpanEnd(this);
                if (measuredStart >= 0 && measuredEnd >= measuredStart) {
                    ownStart = measuredStart;
                    ownEnd = measuredEnd;
                }
            }
            int spanStart = Math.max(lineStart, ownStart);
            int spanEnd = Math.min(lineEnd, ownEnd);
            if (spanEnd <= spanStart) return;
            // Use the paint of the actual line, not a guessed font size. Learning text
            // can be 13sp/15sp while preview text is 16sp; a fixed size made the blue
            // line run into the next word on smaller learning text.
            float startX = left + measureWidth(paint, text, lineStart, spanStart);
            float endX = left + measureWidth(paint, text, lineStart, spanEnd);
            if (endX <= startX) return;
            int previousColor = paint.getColor();
            Paint.Style previousStyle = paint.getStyle();
            paint.setColor(color);
            paint.setStyle(Paint.Style.FILL);
            canvas.drawRect(startX, baseline + 2, endX, baseline + 4, paint);
            paint.setStyle(previousStyle);
            paint.setColor(previousColor);
        }

        /** Measure only this span's part of a line, including inline replacement spans. */
        private static float measureWidth(Paint paint, CharSequence text, int from, int to) {
            float total = 0f;
            int index = from;
            while (index < to) {
                android.text.style.ReplacementSpan replacement = null;
                if (text instanceof android.text.Spanned) {
                    android.text.Spanned spanned = (android.text.Spanned) text;
                    android.text.style.ReplacementSpan[] spans = spanned.getSpans(
                            index, index + 1, android.text.style.ReplacementSpan.class);
                    if (spans != null && spans.length > 0) replacement = spans[0];
                }
                if (replacement != null) {
                    total += replacement.getSize(paint, text, index, index + 1, null);
                    index++;
                    continue;
                }
                int runEnd = index + 1;
                while (runEnd < to && !hasReplacement(text, runEnd)) runEnd++;
                total += paint.measureText(text, index, runEnd);
                index = runEnd;
            }
            return total;
        }

        private static boolean hasReplacement(CharSequence text, int index) {
            if (!(text instanceof android.text.Spanned)) return false;
            android.text.Spanned spanned = (android.text.Spanned) text;
            android.text.style.ReplacementSpan[] spans = spanned.getSpans(
                    index, index + 1, android.text.style.ReplacementSpan.class);
            return spans != null && spans.length > 0;
        }
    }
}
