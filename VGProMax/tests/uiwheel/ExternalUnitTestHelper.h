#pragma once

#include <QAbstractSpinBox>
#include <QGridLayout>
#include <QLabel>

inline const QLabel* findGridExternalUnit(QLayout& layout, const QAbstractSpinBox& editor, const QString& unit) {
    if (auto* grid = qobject_cast<QGridLayout*>(&layout)) {
        const auto index = grid->indexOf(&editor);
        if (index >= 0) {
            int editorRow, editorColumn, editorRows, editorColumns;
            grid->getItemPosition(index, &editorRow, &editorColumn, &editorRows, &editorColumns);
            for (int item = 0; item < grid->count(); ++item) {
                const auto* label = qobject_cast<QLabel*>(grid->itemAt(item)->widget());
                if (!label || label->text().trimmed() != unit) continue;
                int row, column, rows, columns;
                grid->getItemPosition(item, &row, &column, &rows, &columns);
                if (row == editorRow && column >= editorColumn + editorColumns) return label;
            }
        }
    }
    for (int item = 0; item < layout.count(); ++item)
        if (auto* nested = layout.itemAt(item)->layout())
            if (const auto* label = findGridExternalUnit(*nested, editor, unit)) return label;
    return nullptr;
}

inline const QLabel* findExternalUnit(const QAbstractSpinBox& editor, const QString& unit) {
    for (const QWidget* parent = editor.parentWidget(); parent && parent != editor.window(); parent = parent->parentWidget()) {
        if (auto* layout = parent->layout())
            if (const auto* label = findGridExternalUnit(*layout, editor, unit)) return label;
        const QLabel* match = nullptr;
        for (const auto* label : parent->findChildren<QLabel*>(QString{}, Qt::FindDirectChildrenOnly)) {
            if (label->text().trimmed() != unit) continue;
            if (match) return nullptr;
            match = label;
        }
        if (match) return match;
    }
    return nullptr;
}
