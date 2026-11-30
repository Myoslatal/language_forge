package io.github.myoslatal.languageforge;

import java.util.ArrayList;
import java.util.List;

/**
 * Structured rich-text tags used by question text and formatting help.
 *
 * Syntax: #<name#arg1#arg2...>. A tag with no '#' inside its content is kept as a
 * word reference; tags whose content contains '#' are functional tags. Arguments may
 * contain nested tags and key<value> pairs. l/r/s are the escapes for <, > and #.
 */
final class RichText {
    private RichText() {}

    static final class Node {
        String kind;
        String name = "";
        String text = "";
        String code = "";
        String raw = "";
        String color = "";
        String secondColor = "";
        float number;
        List<Node> children = new ArrayList<>();
        List<List<List<Node>>> table = new ArrayList<>();

        Node(String kind) { this.kind = kind; }
    }

    static final class Arg {
        String raw = "";
        String key = "";
        String value = "";
        boolean keyValue;
        List<Node> children = new ArrayList<>();
    }

    static List<Node> parse(String source) {
        List<Node> result = new ArrayList<>();
        String text = source == null ? "" : source;
        StringBuilder plain = new StringBuilder();
        int i = 0;
        while (i < text.length()) {
            char c = text.charAt(i);
            if (c != '#') {
                plain.append(c);
                i++;
                continue;
            }
            int open = i + 1;
            while (open < text.length() && Character.isWhitespace(text.charAt(open))) open++;
            if (open >= text.length() || text.charAt(open) != '<') {
                plain.append(c);
                i++;
                continue;
            }
            int close = findTagEnd(text, open);
            if (close < 0) {
                // Incomplete tags are displayed verbatim and never throw.
                plain.append(text.substring(i));
                i = text.length();
                break;
            }
            appendText(result, plain.toString());
            plain.setLength(0);
            String raw = text.substring(i, close + 1);
            String content = text.substring(open + 1, close);
            Node node = parseTag(content, raw);
            result.add(node);
            i = close + 1;
        }
        appendText(result, plain.toString());
        return result;
    }

    /** Finds the matching > of a tag; angle brackets used by nested/key-value args are balanced. */
    private static int findTagEnd(String source, int open) {
        int depth = 0;
        for (int i = open; i < source.length(); i++) {
            char c = source.charAt(i);
            if (c == '<') depth++;
            else if (c == '>') {
                depth--;
                if (depth == 0) return i;
            }
        }
        return -1;
    }

    private static Node parseTag(String content, String raw) {
        List<String> parts = split(content, '#');
        String name = parts.isEmpty() ? "" : parts.get(0).trim();
        List<Arg> args = new ArrayList<>();
        for (int i = 1; i < parts.size(); i++) {
            String part = parts.get(i);
            if (part.isEmpty() && i == parts.size() - 1) continue;
            args.add(parseArg(part));
        }
        Node node = new Node("tag");
        node.name = name;
        node.raw = raw;
        String lower = name;
        if (lower.isEmpty()) {
            node.kind = "raw";
            node.text = raw;
            return node;
        }
        switch (lower) {
            case "endl":
                node.kind = "break";
                return node;
            case "l":
            case "r":
            case "s":
                node.kind = "text";
                node.text = "l".equals(lower) ? "<" : "r".equals(lower) ? ">" : "#";
                return node;
            case "word": {
                node.kind = "word";
                node.code = argText(args, 0);
                if (node.code.isEmpty()) node.kind = "raw";
                return node;
            }
            case "wordaudio":
                node.kind = "wordaudio";
                node.code = argText(args, 0);
                return node;
            case "audio":
                node.kind = "audio";
                node.code = argText(args, 0);
                return node;
            case "img":
                node.kind = "image";
                node.code = argText(args, 0);
                return node;
            case "color": {
                int firstText = 1;
                String color = argText(args, 0);
                if (color.isEmpty() && args.size() > 1) {
                    color = argText(args, 1);
                    firstText = 2;
                }
                node.kind = "style";
                node.color = normalizeColor(color);
                node.children = parse(joinArgs(args, firstText));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "size": {
                node.kind = "style";
                try { node.number = Float.parseFloat(argText(args, 0)); }
                catch (Exception e) { node.number = 1f; }
                node.children = parse(joinArgs(args, 1));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "font":
                node.kind = "style";
                node.code = argText(args, 0);
                node.children = parse(joinArgs(args, 1));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            case "strong":
            case "b":
            case "i": {
                node.kind = "style";
                node.children = parse(joinArgs(args, 0));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "title": {
                node.kind = "style";
                try { node.number = Integer.parseInt(argText(args, 0)); }
                catch (Exception e) { node.number = 1; }
                node.children = parse(joinArgs(args, 1));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "block": {
                node.kind = "block";
                node.color = normalizeColor(argText(args, 0));
                node.secondColor = normalizeColor(argText(args, 1));
                try { node.number = Float.parseFloat(argText(args, 2)); }
                catch (Exception e) { node.number = 1f; }
                node.children = parse(joinArgs(args, 3));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "underline": {
                node.kind = "style";
                node.color = normalizeColor(argText(args, 0));
                node.children = parse(joinArgs(args, 1));
                if (node.children.isEmpty()) node.text = raw;
                return node;
            }
            case "table":
                node.kind = "table";
                node.table = parseTable(args, raw);
                return node;
            default:
                // A single bare code is a vocabulary reference (legacy compatibility).
                if (args.isEmpty()) {
                    node.kind = "ref";
                    node.code = name;
                    return node;
                }
                node.kind = "raw";
                node.text = raw;
                return node;
        }
    }

    private static List<List<List<Node>>> parseTable(List<Arg> args, String raw) {
        List<List<List<Node>>> rows = new ArrayList<>();
        for (Arg arg : args) {
            List<List<Node>> cells = new ArrayList<>();
            if (arg.keyValue) {
                List<Node> keyCell = new ArrayList<>();
                keyCell.add(text(arg.key));
                cells.add(keyCell);
                List<String> cellParts = split(arg.value, '#');
                for (String cell : cellParts) {
                    if (!cell.isEmpty()) {
                        String cellSource = cell.startsWith("<") && cell.indexOf('#') > 0
                                ? "#" + cell : cell;
                        cells.add(parse(cellSource));
                    }
                }
            } else if (!arg.children.isEmpty()) {
                // A nested tag argument becomes one row; its content split into cells.
                String value = arg.raw.startsWith("<") ? arg.raw.substring(1,
                        Math.max(1, arg.raw.length() - 1)) : arg.raw;
                for (String cell : split(value, '#')) {
                    if (!cell.isEmpty()) {
                        String cellSource = cell.startsWith("<") && cell.indexOf('#') > 0
                                ? "#" + cell : cell;
                        cells.add(parse(cellSource));
                    }
                }
            } else {
                cells.add(parse(arg.raw));
            }
            if (!cells.isEmpty()) rows.add(cells);
        }
        if (rows.isEmpty()) {
            List<List<Node>> row = new ArrayList<>();
            row.add(parse(raw));
            rows.add(row);
        }
        return rows;
    }

    private static Arg parseArg(String part) {
        Arg arg = new Arg();
        arg.raw = part;
        String value = part;
        if (value.startsWith("<") && value.endsWith(">")) {
            String inner = value.substring(1, value.length() - 1);
            arg.children = parse(inner);
            return arg;
        }
        int open = value.indexOf('<');
        if (open > 0 && value.endsWith(">")) {
            arg.keyValue = true;
            arg.key = value.substring(0, open).trim();
            arg.value = value.substring(open + 1, value.length() - 1);
            arg.children = parse(arg.value);
            return arg;
        }
        arg.value = value;
        return arg;
    }

    private static String argText(List<Arg> args, int index) {
        if (index < 0 || index >= args.size()) return "";
        return args.get(index).raw.trim();
    }

    private static String joinArgs(List<Arg> args, int start) {
        StringBuilder out = new StringBuilder();
        for (int i = Math.max(0, start); i < args.size(); i++) {
            String value = args.get(i).raw;
            if (value == null || value.isEmpty()) continue;
            boolean nestedTag = value.startsWith("<") && value.indexOf('#') > 0;
            if (out.length() > 0 || nestedTag) out.append('#');
            out.append(value);
        }
        return out.toString();
    }

    static List<String> split(String source, char separator) {
        List<String> result = new ArrayList<>();
        StringBuilder part = new StringBuilder();
        int depth = 0;
        for (int i = 0; i < source.length(); i++) {
            char c = source.charAt(i);
            if (c == '<') depth++;
            else if (c == '>' && depth > 0) depth--;
            if (c == separator && depth == 0) {
                result.add(part.toString());
                part.setLength(0);
            } else {
                part.append(c);
            }
        }
        result.add(part.toString());
        return result;
    }

    static String normalizeColor(String raw) {
        String value = raw == null ? "" : raw.trim();
        if (value.startsWith("#")) value = value.substring(1);
        if (value.length() != 6 && value.length() != 8) return "";
        for (int i = 0; i < value.length(); i++) {
            if (Character.digit(value.charAt(i), 16) < 0) return "";
        }
        return value;
    }

    private static void appendText(List<Node> list, String text) {
        if (text == null || text.isEmpty()) return;
        if (!list.isEmpty() && "text".equals(list.get(list.size() - 1).kind)) {
            Node last = list.get(list.size() - 1);
            last.text += text;
        } else {
            Node node = new Node("text");
            node.text = text;
            list.add(node);
        }
    }

    private static Node text(String value) {
        Node node = new Node("text");
        node.text = value;
        return node;
    }

    /** Visible source form for a node, used by fallback rendering. */
    static String rawOf(Node node) {
        if (node == null) return "";
        if (node.raw != null && !node.raw.isEmpty()) return node.raw;
        if ("text".equals(node.kind)) return node.text;
        return "";
    }

    private static String argText(List<Arg> args, int index, String fallback) {
        String text = argText(args, index);
        return text.isEmpty() ? fallback : text;
    }
}
