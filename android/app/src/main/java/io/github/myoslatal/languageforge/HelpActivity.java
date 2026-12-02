package io.github.myoslatal.languageforge;

import android.graphics.Color;
import android.graphics.Typeface;
import android.media.MediaPlayer;
import android.os.Bundle;
import android.text.method.LinkMovementMethod;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;

import androidx.annotation.Nullable;

import io.github.myoslatal.languageforge.uikit.ForgeActivity;
import io.github.myoslatal.languageforge.uikit.ForgeButton;

/** Help home and the tag syntax/rendering help page. */
public class HelpActivity extends ForgeActivity {
    public static final String EXTRA_FOLDER_NAME = "folderName";

    private File projectDirectory;
    private String courseId = "";
    private VocabularyStore vocabulary;
    private FontStore fonts;
    private RichTextRenderer renderer;
    private RichTextBlockBuilder blockBuilder;
    private LinearLayout content;
    private LinearLayout topbarView;
    private ScrollView scrollView;
    private TextView title;
    private MediaPlayer player;
    private boolean formatPage;

    @Override
    protected void onCreate(@Nullable Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        String folder = getIntent().getStringExtra(EXTRA_FOLDER_NAME);
        if (folder != null && !folder.isEmpty()) {
            projectDirectory = VocabularyStore.resolveProjectDirectory(this, folder);
        }
        if (projectDirectory != null) {
            vocabulary = new VocabularyStore(projectDirectory);
            vocabulary.load();
            fonts = new FontStore(projectDirectory);
            ProjectStructure structure = ProjectStructure.load(projectDirectory);
            if (!structure.chapters.isEmpty() && !structure.chapters.get(0).units.isEmpty()
                    && !structure.chapters.get(0).units.get(0).courses.isEmpty()) {
                courseId = structure.chapters.get(0).units.get(0).courses.get(0).id;
            }
            renderer = new RichTextRenderer(this, projectDirectory, courseId, vocabulary, fonts,
                    (file, start, end, label) -> play(file, start, end));
            blockBuilder = new RichTextBlockBuilder(this, projectDirectory, courseId,
                    vocabulary, fonts);
        }
        setContentView(buildRoot());
        applyTopInset(topbarView);
        applyBottomInset(scrollView);
        showHome();
    }

    private View buildRoot() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(getColor(R.color.forge_bg));
        LinearLayout topbar = new LinearLayout(this);
        topbarView = topbar;
        topbar.setGravity(Gravity.CENTER_VERTICAL);
        topbar.setPadding(dp(10), dp(8), dp(10), dp(8));
        topbar.setBackgroundResource(R.drawable.forge_bg_topbar);
        ForgeButton back = new ForgeButton(this);
        back.setVariant(ForgeButton.VARIANT_GHOST);
        back.setText("←");
        back.setOnClickListener(v -> {
            if (formatPage) showHome();
            else finish();
        });
        topbar.addView(back, new LinearLayout.LayoutParams(dp(46), dp(44)));
        title = new TextView(this);
        title.setTextSize(20);
        title.setTextColor(getColor(R.color.forge_text));
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setPadding(dp(8), 0, 0, 0);
        topbar.addView(title, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        root.addView(topbar);
        ScrollView scroll = new ScrollView(this);
        scrollView = scroll;
        content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(18), dp(14), dp(18), dp(30));
        scroll.addView(content);
        root.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        return root;
    }

    private void showHome() {
        formatPage = false;
        title.setText("帮助");
        content.removeAllViews();
        content.addView(text("Nostongue Forge 使用帮助", 20, R.color.forge_text, true));
        content.addView(text("选择一项查看详细说明。帮助页面本身由新的格式标签渲染器绘制。",
                13, R.color.forge_muted, false));
        content.addView(button("格式标签用法", this::showFormatHelp));
        content.addView(text("常用入口", 12, R.color.forge_muted, true));
        content.addView(text("• 项目资源：词汇、字体、图片、音频编码\n"
                + "• 题目编辑器：编辑 / 文本效果预览切换\n"
                + "• 资源编码用于 #<word#编码#>、#<img#编码#>、#<audio#编码#>、#<font#编码#文本#> 等标签",
                14, R.color.forge_text, false));
    }

    private void showFormatHelp() {
        formatPage = true;
        title.setText("格式标签用法");
        content.removeAllViews();
        content.addView(text("格式标签帮助", 22, R.color.forge_text, true));
        content.addView(text("所有题目文本都支持 #<...> 富文本标签。普通 #<编码> 仍是词汇引用；"
                + "内容含 # 时按功能标签解析；未知或不完整标签会原样显示，不会崩溃。",
                14, R.color.forge_text, false));
        content.addView(text("效果预览（由同一渲染器绘制）", 13, R.color.forge_muted, true));
        if (renderer == null || blockBuilder == null) {
            content.addView(text(richFallbackDemo().toString(), 15, R.color.forge_text, false));
        } else {
            LinearLayout demoHost = new LinearLayout(this);
            demoHost.setOrientation(LinearLayout.VERTICAL);
            demoHost.setPadding(0, dp(4), 0, dp(10));
            blockBuilder.render(buildRichDemo(), demoHost);
            content.addView(demoHost);
        }

        content.addView(text("语法速查", 13, R.color.forge_muted, true));
        String syntax = "标签形式：#<名称#参数1#参数2#...>\n"
                + "转义：#<l#> = <   #<r#> = >   #<s#> = #   #<endl#> = 换行\n"
                + "普通词汇：#<编码#>（兼容全部词条类型，图片词显示图片）\n"
                + "word：#<word#编码#>\n"
                + "wordaudio：#<wordaudio#编码#>（词汇示例音频）\n"
                + "audio：#<audio#资源编码#>（课程/项目音频）\n"
                + "img：#<img#资源编码#>\n"
                + "color：#<color#ff3366#文本#>\n"
                + "size：#<size#1.2#文本#>\n"
                + "font：#<font#字体编码#文本#>\n"
                + "strong / b：#<strong#文本#>；i：#<i#文本#>\n"
                + "title：#<title#1#标题#>\n"
                + "block：#<block#边框色#填充色#厚度#文本#>\n"
                + "underline：#<underline#颜色#文本#>\n"
                + "table：#<table#行1<格1#格2>#行2<格3#格4>>\n"
                + "颜色：6 位 RRGGBB 或 8 位 AARRGGBB；不写 #，若写 # 需使用 #<s#> 转义。";
        TextView code = text(syntax, 13, R.color.forge_text, false);
        code.setTypeface(Typeface.MONOSPACE);
        code.setTextIsSelectable(true);
        code.setBackgroundColor(getColor(R.color.forge_panel));
        code.setPadding(dp(10), dp(10), dp(10), dp(10));
        content.addView(code);
        content.addView(text("嵌套示例：#<color#ff3366#外层 #<size#1.3#放大#> 与 #<word#aaa#>#>",
                13, R.color.forge_muted, false));
    }

    private String buildRichDemo() {
        StringBuilder source = new StringBuilder();
        source.append("#<title#1#富文本效果#>#<endl#>");
        source.append("普通文本 + #<color#ff3366#彩色#<size#1.25#缩放#>#> + ")
                .append("#<strong#Strong 加粗#> + #<b#Bold 粗体#> + #<i#Italic 斜体#> + ")
                .append("#<underline#ff9900#彩色下划线#>#<endl#>")
                .append("紧邻子标签：#<underline#ff0000##<color#ffff00#aaa>>#<endl#>")
                .append("8 位颜色：#<underline#FF0000FF#八位蓝#>#<endl#>");
        source.append("转义：#<l#> 小于、#<r#> 大于、#<s#> 井号；换行用 #<endl#>。#<endl#>");
        VocabularyEntry text = firstVocab(VocabularyEntry.TYPE_TEXT);
        VocabularyEntry unicode = firstVocab(VocabularyEntry.TYPE_UNICODE);
        VocabularyEntry combo = firstVocab(VocabularyEntry.TYPE_COMBO);
        VocabularyEntry image = firstVocab(VocabularyEntry.TYPE_IMAGE);
        if (text != null) source.append("word：").append("#<word#").append(codeOf(text)).append("#>#<endl#>");
        if (unicode != null) source.append("Unicode：").append("#<word#").append(codeOf(unicode)).append("#>#<endl#>");
        if (combo != null) source.append("组合：").append("#<word#").append(codeOf(combo)).append("#>#<endl#>");
        if (image != null) source.append("手写图片词：").append("#<word#").append(codeOf(image)).append("#>#<endl#>");
        if (text != null) source.append("wordaudio：").append("#<wordaudio#").append(codeOf(text)).append("#>#<endl#>");
        ProjectImage imageResource = firstImage();
        if (imageResource != null) source.append("img：").append("#<img#").append(imageResource.code).append("#>#<endl#>");
        ProjectAudio audio = firstAudio();
        if (audio != null) source.append("audio：").append("#<audio#").append(audio.code).append("#>#<endl#>");
        if (fonts != null && !fonts.fonts.isEmpty()) {
            ProjectFont font = fonts.fonts.get(0);
            if (font.code != null && !font.code.isEmpty()) {
                source.append("font：").append("#<font#").append(font.code).append("#字体示例#>").append("#<endl#>");
            }
        }
        source.append("table：#<table#行1<格A#<b#格B粗#>>#行2<格C#格D>>#<endl#>");
        source.append("手写词 wordaudio：#<wordaudio#imgword#>#<endl#>");
        source.append("宽表压力测试（可横向滑动）：#<endl#>");
        source.append("#<table#表头<#<b#粗体#>#<i#斜体#>#<color#ff3366#彩色#>#<font#pfont#字体#>#<img#pimg#>#<audio#paud#>#<underline#ff9900#下划线#>#<wordaudio#imgword#>>#第1行<#<word#aaa#>#<u12#>#<combo#>#<b#B#>#<i#I#>#<color#00aa00#绿#>#<img#pimg#>#<audio#paud#>>#第2行<#<s#转义#>#<l#小于#>#<r#大于#>#<no-such#未知#>#<img#missing#>#<audio#missing#>#<word#missing#>#<font#bad#字体#>>>#<endl#>");
        source.append("block：#<block#ff3366#fff3cd#2#边框/填充框#>#<endl#>");
        source.append("未知标签安全显示：#<no-such-tag#x#>");
        return source.toString();
    }

    private CharSequence richFallbackDemo() {
        return "格式标签帮助需要打开一个项目；示例 word/img/audio/font 会根据当前项目资源生成。";
    }

    private VocabularyEntry firstVocab(String type) {
        if (vocabulary == null) return null;
        for (VocabularyEntry entry : vocabulary.entries) {
            if (type.equals(entry.type) && !codeOf(entry).isEmpty()) return entry;
        }
        return null;
    }

    private String codeOf(VocabularyEntry entry) {
        if (entry == null || entry.codes.isEmpty()) return "";
        String code = entry.codes.get(0);
        return code == null ? "" : code.trim();
    }

    private ProjectImage firstImage() {
        if (projectDirectory == null) return null;
        ImageStore store = new ImageStore(projectDirectory);
        for (ProjectImage image : store.images) if (!image.code.isEmpty()) return image;
        if (!courseId.isEmpty()) {
            store = new ImageStore(projectDirectory, courseId);
            for (ProjectImage image : store.images) if (!image.code.isEmpty()) return image;
        }
        return null;
    }

    private ProjectAudio firstAudio() {
        if (projectDirectory == null) return null;
        AudioStore store = new AudioStore(projectDirectory);
        for (ProjectAudio audio : store.audios) if (!audio.code.isEmpty()) return audio;
        if (!courseId.isEmpty()) {
            store = new AudioStore(projectDirectory, courseId);
            for (ProjectAudio audio : store.audios) if (!audio.code.isEmpty()) return audio;
        }
        return null;
    }

    private void play(File file, long start, long end) {
        if (player != null) {
            try { player.release(); } catch (Exception ignored) {}
        }
        try {
            player = new MediaPlayer();
            player.setDataSource(file.getAbsolutePath());
            player.prepare();
            if (start > 0) player.seekTo((int) start);
            player.start();
        } catch (Exception ignored) {
            player = null;
        }
    }

    private TextView text(String value, int size, int color, boolean bold) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(getColor(color));
        if (bold) view.setTypeface(Typeface.DEFAULT_BOLD);
        view.setLineSpacing(dp(4), 1f);
        return view;
    }

    private ForgeButton button(String label, Runnable action) {
        ForgeButton button = new ForgeButton(this);
        button.setAllCaps(false);
        button.setText(label);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    @Override
    protected void onDestroy() {
        if (player != null) {
            try { player.release(); } catch (Exception ignored) {}
            player = null;
        }
        super.onDestroy();
    }
}
