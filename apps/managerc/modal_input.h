#ifndef MANAGERC_MODAL_INPUT_H
#define MANAGERC_MODAL_INPUT_H

/* Cursor positions are byte offsets at UTF-8 codepoint boundaries. */
static int modal_utf8_step(const char *text, int offset, int direction) {
    if (direction < 0 && offset > 0) {
        --offset;
        while (offset > 0 && (text[offset] & 0xc0) == 0x80) --offset;
    } else if (direction > 0 && text[offset]) {
        ++offset;
        while ((text[offset] & 0xc0) == 0x80) ++offset;
    }
    return offset;
}

typedef struct {
    char *buffer;
    int capacity;
    int *cursor;
    int *select_all;
    int record_undo;
    int skip_text_input;
    int allow_copy;
    int word_break_on_space;
    int overflowed;
    int moved_cursor;
} ModalLineEdit;

static int modal_edit_line(App *app, ModalLineEdit *edit) {
    char *text = edit->buffer;
    int length = (int)cstring8_length(text);
    int position = Clamp(0, *edit->cursor, length);
    int ctrl = key_is_held(&app->input, KEY_CTRL);
    int direction = pressed(app, KEY_RIGHT) - pressed(app, KEY_LEFT);
    int changed = 0;
    edit->overflowed = 0;
    edit->moved_cursor = 0;

    if (edit->allow_copy && ctrl && pressed(app, 'c') && *edit->select_all &&
        app->host && app->host->set_clipboard) {
        app->host->set_clipboard(text);
    }

    if (ctrl && (pressed(app, 'l') || pressed(app, 'a'))) {
        *edit->select_all = length != 0;
        position = length;
        edit->moved_cursor = 1;
    } else if (direction != 0) {
        if (*edit->select_all || ctrl) position = direction < 0 ? 0 : length;
        else position = modal_utf8_step(text, position, direction);
        *edit->select_all = 0;
        edit->moved_cursor = 1;
    }

    if (pressed(app, KEY_BACKSPACE) && (position > 0 || *edit->select_all || ctrl)) {
        if (edit->record_undo) undo_push(app, text, (u64)edit->capacity);
        if (ctrl) {
            position = length;
            if (edit->word_break_on_space) {
                while (position > 0 && (text[position - 1] == ' ' || text[position - 1] == '/')) --position;
                while (position > 0 && text[position - 1] != ' ' && text[position - 1] != '/') --position;
            } else {
                while (position > 1 && text[position - 1] == '/') --position;
                while (position > 0 && text[position - 1] != '/') --position;
            }
            text[position] = '\0';
        } else if (*edit->select_all) {
            position = 0;
            text[0] = '\0';
        } else {
            int previous = modal_utf8_step(text, position, -1);
            MemoryMove(text + previous, text + position, (u64)(length - position + 1));
            position = previous;
        }
        length = (int)cstring8_length(text);
        *edit->select_all = 0;
        changed = 1;
    }

    if (!edit->skip_text_input) {
        int byte_count = (int)Min(app->input.text_len, (u32)HOST_TEXT_INPUT_MAX);
        const u8 *input_bytes = (const u8 *)app->input.text;
        for (int index = 0; index < byte_count;) {
            u8 lead = input_bytes[index];
            if (lead < 32 || (lead >= 127 && lead < 194) || lead > 244) {
                ++index;
                continue;
            }
            int width = lead < 128 ? 1 : lead < 224 ? 2 : lead < 240 ? 3 : 4;
            if (index + width > byte_count) break;
            int valid = 1;
            while (valid < width && (input_bytes[index + valid] & 0xc0) == 0x80) ++valid;
            if (valid != width) {
                index += valid;
                continue;
            }
            if (!changed && edit->record_undo) undo_push(app, text, (u64)edit->capacity);
            if (*edit->select_all) {
                text[0] = '\0';
                position = length = *edit->select_all = 0;
            }
            if (length + width >= edit->capacity) {
                edit->overflowed = 1;
                break;
            }
            MemoryMove(text + position + width, text + position, (u64)(length - position + 1));
            MemoryMove(text + position, input_bytes + index, (u64)width);
            position += width;
            length += width;
            index += width;
            changed = 1;
        }
    }

    *edit->cursor = position;
    return changed;
}

#endif /* MANAGERC_MODAL_INPUT_H */
