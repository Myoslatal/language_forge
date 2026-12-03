package io.github.myoslatal.languageforge;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.MediaPlayer;
import android.os.Handler;
import android.os.Looper;
import android.text.method.LinkMovementMethod;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.HorizontalScrollView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TableLayout;
import android.widget.TableRow;
import android.widget.TextView;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Builds a rich-text document as real Android views. Inline runs use RichTextRenderer
 * spans; tables become TableLayouts, block tags become stroked/filled containers and
 * audio tags become play buttons with live ProgressBars.
 */
final class RichTextBlockBuilder {
    private final Context context;
    private final File projectDirectory;
    private final String courseId;
    private final VocabularyStore vocabulary;
    private final FontStore fonts;
    private final RichTextRenderer inlineRenderer;
    private final ImageStore projectImages;
    private final ImageStore courseImages;
    private final AudioStore projectAudios;
    private final AudioStore courseAudios;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private MediaPlayer inlinePlayer;

    RichTextBlockBuilder(Context context, File projectDirectory, String courseId,
                         VocabularyStore vocabulary, FontStore fonts) {
        this.context = context;
        this.projectDirectory = projectDirectory;
        this.courseId = courseId == null ? "" : courseId;
        this.vocabulary = vocabulary;
        this.fonts = fonts;
        this.inlineRenderer = new RichTextRenderer(context, projectDirectory, this.courseId,
                vocabulary, fonts, (file, start, end, label) -> playInlineAudio(file, start, end));
        this.projectImages = new ImageStore(projectDirectory);
        this.courseImages = this.courseId.isEmpty() ? null
                : new ImageStore(projectDirectory, this.courseId);
        this.projectAudios = new AudioStore(projectDirectory);
        this.courseAudios = this.courseId.isEmpty() ? null
                : new AudioStore(projectDirectory, this.courseId);
    }

    void render(String source, LinearLayout host) {
        renderNodes(RichText.parse(source), host);
    }

    void renderNodes(List<RichText.Node> nodes, LinearLayout host) {
        List<RichText.Node> inline = new ArrayList<>();
        for (int nodeIndex = 0; nodeIndex < nodes.size(); nodeIndex++) {
            RichText.Node node = nodes.get(nodeIndex);
            if (node == null) continue;
            if ("wordaudio".equals(node.kind) && isImageWordAudio(node)
                    && (!inline.isEmpty() || hasFollowingInline(nodes, nodeIndex + 1))) {
                // Handwritten wordaudio inside a sentence/table cell must stay on the
                // same visual run as the surrounding text; a separate control row used
                // to create a large empty line above and below the image.
                inline.add(node);
            } else if ("audio".equals(node.kind) || "wordaudio".equals(node.kind)) {
                flushInline(inline, host);
                appendAudio(node, host);
            } else if ("table".equals(node.kind)) {
                flushInline(inline, host);
                appendTable(node, host);
            } else if ("block".equals(node.kind)) {
                flushInline(inline, host);
                appendBlock(node, host);
            } else {
                inline.add(node);
            }
        }
        flushInline(inline, host);
    }

    private void playInlineAudio(File file, long start, long end) {
        if (inlinePlayer != null) {
            try { inlinePlayer.stop(); } catch (Exception ignored) { }
            try { inlinePlayer.release(); } catch (Exception ignored) { }
            inlinePlayer = null;
        }
        try {
            inlinePlayer = new MediaPlayer();
            inlinePlayer.setDataSource(file.getAbsolutePath());
            inlinePlayer.prepare();
            if (start > 0) inlinePlayer.seekTo((int) start);
            inlinePlayer.setOnCompletionListener(mp -> {
                mp.release();
                if (inlinePlayer == mp) inlinePlayer = null;
            });
            inlinePlayer.start();
        } catch (Exception e) {
            android.util.Log.w("RichAudio", "inline play failed: " + file, e);
        }
    }

    private boolean isImageWordAudio(RichText.Node node) {
        if (!"wordaudio".equals(node.kind)) return false;
        VocabularyEntry entry = findVocab(node.code);
        return entry != null && VocabularyEntry.TYPE_IMAGE.equals(entry.type);
    }

    private boolean hasFollowingInline(List<RichText.Node> nodes, int from) {
        for (int i = Math.max(0, from); i < nodes.size(); i++) {
            RichText.Node node = nodes.get(i);
            if (node == null) continue;
            if ("break".equals(node.kind) || "table".equals(node.kind)
                    || "block".equals(node.kind) || "audio".equals(node.kind)
                    || "wordaudio".equals(node.kind)) return false;
            return true;
        }
        return false;
    }

    private void flushInline(List<RichText.Node> nodes, LinearLayout host) {
        if (nodes.isEmpty()) return;
        TextView view = new TextView(context);
        view.setTextSize(16);
        view.setTextColor(context.getColor(R.color.forge_text));
        view.setLineSpacing(dp(4), 1f);
        view.setText(inlineRenderer.render(new ArrayList<>(nodes)));
        view.setMovementMethod(LinkMovementMethod.getInstance());
        host.addView(view);
        nodes.clear();
    }

    private void appendBlock(RichText.Node node, LinearLayout host) {
        LinearLayout box = new LinearLayout(context);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(10), dp(8), dp(10), dp(8));
        GradientDrawable bg = new GradientDrawable();
        int fill = parseColor(node.secondColor);
        int border = parseColor(node.color);
        bg.setColor(fill == Color.TRANSPARENT ? 0x00000000 : fill);
        int thickness = Math.max(0, Math.round(node.number * dp(1)));
        if (border != Color.TRANSPARENT && thickness > 0) bg.setStroke(thickness, border);
        bg.setCornerRadius(dp(6));
        box.setBackground(bg);
        renderNodes(node.children, box);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(3);
        lp.bottomMargin = dp(3);
        host.addView(box, lp);
    }

    private void appendTable(RichText.Node node, LinearLayout host) {
        TableLayout table = new TableLayout(context);
        table.setStretchAllColumns(false);
        table.setShrinkAllColumns(false);
        GradientDrawable tableBg = new GradientDrawable();
        tableBg.setColor(0x00000000);
        tableBg.setStroke(dp(1), context.getColor(R.color.forge_line));
        table.setBackground(tableBg);
        int columns = 1;
        for (List<List<RichText.Node>> row : node.table) {
            columns = Math.max(columns, row.size());
        }
        for (List<List<RichText.Node>> row : node.table) {
            TableRow tableRow = new TableRow(context);
            for (int col = 0; col < columns; col++) {
                List<RichText.Node> cellNodes = col < row.size()
                        ? row.get(col) : new ArrayList<>();
                LinearLayout cell = new LinearLayout(context);
                cell.setOrientation(LinearLayout.VERTICAL);
                cell.setPadding(dp(8), dp(6), dp(8), dp(6));
                GradientDrawable cellBg = new GradientDrawable();
                cellBg.setColor(context.getColor(R.color.forge_panel));
                cellBg.setStroke(dp(1), context.getColor(R.color.forge_line));
                cell.setBackground(cellBg);
                cell.setMinimumWidth(dp(110));
                renderNodes(cellNodes, cell);
                TableRow.LayoutParams lp = new TableRow.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                tableRow.addView(cell, lp);
            }
            table.addView(tableRow, new TableLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        HorizontalScrollView scroller = new HorizontalScrollView(context);
        scroller.setFillViewport(false);
        scroller.setHorizontalScrollBarEnabled(true);
        scroller.setOverScrollMode(View.OVER_SCROLL_IF_CONTENT_SCROLLS);
        scroller.addView(table, new HorizontalScrollView.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(4);
        lp.bottomMargin = dp(4);
        host.addView(scroller, lp);
    }

    private void appendAudio(RichText.Node node, LinearLayout host) {
        String relative = "";
        String label = node.code;
        long start = 0;
        long duration = 0;
        boolean imageWord = false;
        Bitmap imageBitmap = null;
        if ("wordaudio".equals(node.kind)) {
            VocabularyEntry entry = findVocab(node.code);
            if (entry == null) {
                host.addView(placeholder("〔词汇缺失：" + node.code + "〕"));
                return;
            }
            imageWord = VocabularyEntry.TYPE_IMAGE.equals(entry.type);
            relative = entry.audio;
            start = entry.audioStart;
            duration = entry.audioDuration;
            if (imageWord) {
                label = "发音";
                imageBitmap = MediaFiles.loadProjectImage(projectDirectory, entry.image);
            } else {
                label = vocabulary.displayName(entry);
            }
        } else {
            ProjectAudio audio = findAudio(node.code);
            if (audio == null) {
                host.addView(placeholder("〔音频缺失：" + node.code + "〕"));
                return;
            }
            relative = audio.file;
            label = audio.name.isEmpty() ? audio.code : audio.name;
            duration = audio.duration;
        }
        LinearLayout row = new LinearLayout(context);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        if (imageWord) {
            if (imageBitmap != null) {
                ImageView image = new ImageView(context);
                image.setScaleType(ImageView.ScaleType.FIT_CENTER);
                int height = dp(26);
                int width = Math.max(dp(32), imageBitmap.getWidth() * height
                        / Math.max(1, imageBitmap.getHeight()));
                row.addView(image, new LinearLayout.LayoutParams(width, height));
                image.setImageBitmap(imageBitmap);
            } else {
                row.addView(placeholder("〔手写图缺失〕"));
            }
            row.addView(new View(context), new LinearLayout.LayoutParams(dp(2), 1));
        }
        File file = MediaFiles.resolveProjectFile(projectDirectory, relative);
        if (file == null || !file.isFile()) {
            row.addView(placeholder("〔音频缺失：" + label + "〕"));
            host.addView(row);
            return;
        }
        row.addView(new RichAudioControl(label, file, start, duration));
        host.addView(row);
    }

    private TextView placeholder(String text) {
        TextView view = new TextView(context);
        view.setText(text);
        view.setTextSize(14);
        view.setTextColor(0xFFB45309);
        view.setPadding(0, dp(2), 0, dp(2));
        return view;
    }

    private VocabularyEntry findVocab(String code) {
        if (vocabulary == null || code == null) return null;
        VocabularyEntry entry = TokenCodec.findByCode(vocabulary, code);
        if (entry != null) return entry;
        for (VocabularyEntry candidate : vocabulary.entries) {
            if (candidate.id.equals(code.trim())) return candidate;
        }
        return null;
    }

    private ProjectImage findImage(String code) {
        ProjectImage found = findImage(projectImages, code);
        if (found == null && courseImages != null) found = findImage(courseImages, code);
        return found;
    }

    private static ProjectImage findImage(ImageStore store, String code) {
        if (store == null || code == null) return null;
        String value = code.trim();
        for (ProjectImage image : store.images) {
            if (image.code != null && image.code.trim().equals(value)) return image;
        }
        return null;
    }

    private ProjectAudio findAudio(String code) {
        ProjectAudio found = findAudio(projectAudios, code);
        if (found == null && courseAudios != null) found = findAudio(courseAudios, code);
        return found;
    }

    private static ProjectAudio findAudio(AudioStore store, String code) {
        if (store == null || code == null) return null;
        String value = code.trim();
        for (ProjectAudio audio : store.audios) {
            if (audio.code != null && audio.code.trim().equals(value)) return audio;
        }
        return null;
    }

    private int parseColor(String value) {
        String text = value == null ? "" : value.trim();
        if (text.length() != 6 && text.length() != 8) return Color.TRANSPARENT;
        try {
            long color = Long.parseLong(text, 16);
            return text.length() == 8 ? (int) color : 0xFF000000 | (int) color;
        } catch (Exception e) {
            return Color.TRANSPARENT;
        }
    }

    private int dp(int value) {
        return Math.round(value * context.getResources().getDisplayMetrics().density);
    }

    private static RichAudioControl activeAudio;

    private final class RichAudioControl extends LinearLayout {
        private final String label;
        private final File file;
        private final long start;
        private final long duration;
        private final TextView button;
        private final ProgressBar progress;
        private final TextView status;
        private MediaPlayer player;
        private final Runnable ticker = new Runnable() {
            @Override public void run() {
                if (player == null) return;
                try {
                    int position = player.getCurrentPosition();
                    progress.setProgress(position);
                    status.setText(format(position) + " / " + format(duration));
                    if (player.isPlaying()) handler.postDelayed(this, 120);
                } catch (Exception ignored) { }
            }
        };

        RichAudioControl(String label, File file, long start, long duration) {
            super(context);
            this.label = label;
            this.file = file;
            this.start = start;
            this.duration = duration;
            setOrientation(HORIZONTAL);
            setGravity(Gravity.CENTER_VERTICAL);
            setPadding(0, dp(2), 0, dp(2));
            button = new TextView(context);
            button.setText("▶ " + label);
            button.setTextSize(15);
            button.setTextColor(0xFF2F6FEB);
            button.setTypeface(Typeface.DEFAULT_BOLD);
            button.setPadding(0, dp(3), dp(8), dp(3));
            button.setOnClickListener(v -> toggle());
            addView(button);
            progress = new ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal);
            progress.setMax((int) Math.max(1, duration));
            progress.setProgress(0);
            progress.setLayoutParams(new LinearLayout.LayoutParams(0, dp(12), 1f));
            addView(progress);
            status = new TextView(context);
            status.setTextSize(11);
            status.setTextColor(context.getColor(R.color.forge_muted));
            status.setPadding(dp(8), 0, 0, 0);
            status.setText("0:00 / " + format(duration));
            addView(status);
        }

        private void toggle() {
            if (player != null && player.isPlaying()) {
                stop();
                return;
            }
            stopActive();
            activeAudio = this;
            try {
                player = new MediaPlayer();
                player.setDataSource(file.getAbsolutePath());
                player.prepare();
                if (start > 0) player.seekTo((int) start);
                player.setOnCompletionListener(mp -> stop());
                player.setOnErrorListener((mp, what, extra) -> {
                    android.util.Log.w("RichAudio", "player error " + what + "/" + extra);
                    stop();
                    return true;
                });
                player.start();
                button.setText("⏸ " + label);
                progress.setMax((int) Math.max(1, duration));
                progress.setProgress(0);
                handler.post(ticker);
            } catch (Exception e) {
                android.util.Log.w("RichAudio", "play failed: " + file, e);
                stop();
            }
        }

        private void stop() {
            handler.removeCallbacks(ticker);
            if (player != null) {
                try { player.stop(); } catch (Exception ignored) { }
                try { player.release(); } catch (Exception ignored) { }
                player = null;
            }
            if (button != null) button.setText("▶ " + label);
            if (activeAudio == this) activeAudio = null;
        }

        @Override protected void onDetachedFromWindow() {
            stop();
            super.onDetachedFromWindow();
        }
    }

    private static void stopActive() {
        if (activeAudio != null) activeAudio.stop();
    }

    private static String format(long millis) {
        long seconds = Math.max(0, millis) / 1000;
        return String.format(Locale.ROOT, "%d:%02d", seconds / 60, seconds % 60);
    }
}
