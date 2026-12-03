package io.github.myoslatal.languageforge;

import android.graphics.Color;
import android.text.Editable;
import android.text.Spanned;
import android.text.TextWatcher;
import android.text.style.ForegroundColorSpan;
import android.text.style.UnderlineSpan;
import android.widget.EditText;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Shared syntax highlighting for every rich-text editor field. It deliberately only
 * handles fields explicitly attached by the question editor; search boxes and other
 * plain inputs never receive this watcher.
 */
final class RichTextSyntaxHighlighter {
    private static final Pattern COLOR_PARAM = Pattern.compile(
            "#<(?:color|underline|block)#([0-9A-Fa-f]{6,8})");
    private static final Pattern BLOCK_FILL = Pattern.compile(
            "#<block#[0-9A-Fa-f]{6,8}#([0-9A-Fa-f]{6,8})");

    private RichTextSyntaxHighlighter() { }

    static void attach(EditText edit) {
        if (edit == null || edit.getTag(R.id.rich_syntax_highlighter) != null) return;
        edit.setTag(R.id.rich_syntax_highlighter, Boolean.TRUE);
        edit.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) { }
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) { }
            @Override public void afterTextChanged(Editable s) { apply(edit); }
        });
        apply(edit);
    }

    private static void apply(EditText edit) {
        Editable editable = edit.getText();
        if (editable == null) return;
        for (TokenSpan span : editable.getSpans(0, editable.length(), TokenSpan.class)) {
            editable.removeSpan(span);
        }
        for (ColorCodeSpan span : editable.getSpans(0, editable.length(), ColorCodeSpan.class)) {
            editable.removeSpan(span);
        }
        for (ColorUnderlineSpan span : editable.getSpans(0, editable.length(),
                ColorUnderlineSpan.class)) {
            editable.removeSpan(span);
        }
        String source = editable.toString();
        int accent = edit.getContext().getColor(R.color.forge_accent);
        for (int[] range : TokenCodec.tokenRanges(source)) {
            if (range[0] < 0 || range[1] > editable.length()) continue;
            editable.setSpan(new TokenSpan(accent), range[0], range[1],
                    Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
        Matcher colors = COLOR_PARAM.matcher(source);
        while (colors.find()) addColor(editable, colors.group(1), colors.start(1), colors.end(1));
        Matcher fills = BLOCK_FILL.matcher(source);
        while (fills.find()) addColor(editable, fills.group(1), fills.start(1), fills.end(1));
    }

    private static void addColor(Editable editable, String hex, int start, int end) {
        int color;
        try {
            long value = Long.parseLong(hex, 16);
            color = hex.length() == 8 ? (int) value : 0xFF000000 | (int) value;
        } catch (Exception e) {
            return;
        }
        if (start < 0 || end > editable.length()) return;
        editable.setSpan(new ColorCodeSpan(color), start, end,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        editable.setSpan(new ColorUnderlineSpan(), start, end,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
    }

    private static final class TokenSpan extends ForegroundColorSpan {
        TokenSpan(int color) { super(color); }
    }

    private static final class ColorCodeSpan extends ForegroundColorSpan {
        ColorCodeSpan(int color) { super(color); }
    }

    private static final class ColorUnderlineSpan extends UnderlineSpan { }
}
