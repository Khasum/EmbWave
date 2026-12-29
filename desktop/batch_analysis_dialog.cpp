#include "batch_analysis_dialog.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace monitor {

struct BatchAnalysisDialog::Impl : QObject {
    BatchAnalysisDialog *dialog;
    QList<FrameRow> rows;
    QStringList tags;
    QLineEdit *key=new QLineEdit;
    QDoubleSpinBox *minMs=new QDoubleSpinBox;
    QDoubleSpinBox *maxMs=new QDoubleSpinBox;
    QCheckBox *onlyAnomalies=new QCheckBox("仅显示异常帧");
    QCheckBox *includeMissing=new QCheckBox("包含缺测");
    QCheckBox *includeAmbiguous=new QCheckBox("包含多重命中");
    QCheckBox *includeReversed=new QCheckBox("包含时间倒序");
    QCheckBox *includeOutliers=new QCheckBox("包含时延离群");
    QLabel *summary=new QLabel;
    QLabel *stageSummary=new QLabel;
    QTableWidget *table=new QTableWidget;

    explicit Impl(BatchAnalysisDialog *d,const QList<FrameRow> &r,const QStringList &t)
        :QObject(d),dialog(d),rows(r),tags(t) {
        dialog->setObjectName("batchAnalysisDialog");
        dialog->setWindowTitle("批量分析 · 多帧统计与异常筛选");
        dialog->resize(1040,650);
        auto *outer=new QVBoxLayout(dialog);
        auto *form=new QFormLayout;
        key->setObjectName("batchAnalysisKey");
        key->setPlaceholderText("业务键包含文本，留空表示全部");
        form->addRow("业务键",key);
        minMs->setObjectName("batchAnalysisMinMs");
        maxMs->setObjectName("batchAnalysisMaxMs");
        for (auto *spin:{minMs,maxMs}) {
            spin->setRange(0,1.0e12);
            spin->setDecimals(3);
            spin->setSuffix(" ms");
            spin->setSpecialValueText("不限");
        }
        form->addRow("端到端下限",minMs);
        form->addRow("端到端上限",maxMs);
        outer->addLayout(form);
        auto *checks=new QHBoxLayout;
        onlyAnomalies->setObjectName("batchAnalysisOnlyAnomalies");
        includeMissing->setObjectName("batchAnalysisIncludeMissing");
        includeAmbiguous->setObjectName("batchAnalysisIncludeAmbiguous");
        includeReversed->setObjectName("batchAnalysisIncludeReversed");
        includeOutliers->setObjectName("batchAnalysisIncludeOutliers");
        onlyAnomalies->setChecked(false);
        includeMissing->setChecked(true);
        includeAmbiguous->setChecked(true);
        includeReversed->setChecked(true);
        includeOutliers->setChecked(true);
        checks->addWidget(onlyAnomalies);
        checks->addWidget(includeMissing);
        checks->addWidget(includeAmbiguous);
        checks->addWidget(includeReversed);
        checks->addWidget(includeOutliers);
        checks->addStretch();
        auto *apply=new QPushButton("应用筛选");
        apply->setObjectName("batchAnalysisApply");
        checks->addWidget(apply);
        outer->addLayout(checks);
        summary->setObjectName("batchAnalysisSummary");
        summary->setWordWrap(true);
        outer->addWidget(summary);
        stageSummary->setObjectName("batchAnalysisStageSummary");
        stageSummary->setWordWrap(true);
        outer->addWidget(stageSummary);
        table->setObjectName("batchAnalysisTable");
        table->setColumnCount(6);
        table->setHorizontalHeaderLabels({"帧 ID","业务键","端到端 / μs","阶段耗时 / μs","命中状态","定位"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        table->horizontalHeader()->setStretchLastSection(true);
        table->horizontalHeader()->setSectionResizeMode(3,QHeaderView::Stretch);
        outer->addWidget(table,1);
        auto *close=new QPushButton("关闭");
        auto *buttons=new QHBoxLayout;
        buttons->addStretch();
        buttons->addWidget(close);
        outer->addLayout(buttons);
        QObject::connect(close,&QPushButton::clicked,dialog,&QDialog::accept);
        QObject::connect(apply,&QPushButton::clicked,dialog,[this] {refresh();});
        QObject::connect(key,&QLineEdit::returnPressed,dialog,[this] {refresh();});
        QObject::connect(table,&QTableWidget::cellDoubleClicked,dialog,[this](int row,int) {
            if (row<0 || row>=table->rowCount() || !dialog->framePicked) return;
            bool ok=false;
            const auto id=table->item(row,0)->data(Qt::UserRole).toULongLong(&ok);
            if (ok) dialog->framePicked(id);
        });
        refresh();
    }

    static QString durationText(const std::optional<quint64> &ns) {
        return ns ? QString::number(double(*ns)/1000.0,'f',3) : QString("—");
    }

    void refresh() {
        BatchAnalysisFilter filter;
        filter.keyContains=key->text().trimmed();
        filter.onlyAnomalies=onlyAnomalies->isChecked();
        filter.includeMissing=includeMissing->isChecked();
        filter.includeAmbiguous=includeAmbiguous->isChecked();
        filter.includeReversed=includeReversed->isChecked();
        filter.includeOutliers=includeOutliers->isChecked();
        if (minMs->value()>0) filter.minDurationNs=quint64(minMs->value()*1000000.0);
        if (maxMs->value()>0) filter.maxDurationNs=quint64(maxMs->value()*1000000.0);
        const auto result=analyzeFrameRows(rows,tags,filter);
        const auto &s=result.stats;
        auto fmt=[&](const BatchNumericStats &v) {
            if (!v.valid()) return QString("无可用样本");
            return QString("n=%1 · min=%2 · avg=%3 · P50=%4 · P95=%5 · P99=%6 · max=%7 μs")
                .arg(v.count).arg(double(v.minNs)/1000.0,0,'f',3)
                .arg(v.meanNs/1000.0,0,'f',3).arg(double(v.p50Ns)/1000.0,0,'f',3)
                .arg(double(v.p95Ns)/1000.0,0,'f',3).arg(double(v.p99Ns)/1000.0,0,'f',3)
                .arg(double(v.maxNs)/1000.0,0,'f',3);
        };
        summary->setText(QString("总帧 %1 · 筛选后 %2 · 可计算端到端 %3 · 缺测 %4 · 多重命中 %5 · 时间倒序 %6 · 时延离群 %7\n端到端分布 · %8")
            .arg(s.totalFrames).arg(s.selectedFrames).arg(s.usableFrames)
            .arg(s.missingFrames).arg(s.ambiguousFrames).arg(s.reversedFrames)
            .arg(s.outlierFrames).arg(fmt(s.endToEnd)));
        QStringList stages;
        for (const auto &stage:s.stages)
            stages.append(stage.tag+" · "+fmt(stage.duration));
        stageSummary->setText(stages.isEmpty()?QString("没有阶段统计"):"阶段耗时 · "+stages.join("\n"));
        table->setRowCount(0);
        for (const auto &record:result.frames) {
            const int row=table->rowCount();
            table->insertRow(row);
            auto *id=new QTableWidgetItem(QString::number(record.frame.id));
            id->setData(Qt::UserRole,QString::number(record.frame.id));
            table->setItem(row,0,id);
            table->setItem(row,1,new QTableWidgetItem(record.frame.key+
                (record.frame.qualifier.isEmpty()?QString():" / "+record.frame.qualifier)));
            table->setItem(row,2,new QTableWidgetItem(durationText(record.endToEndNs)));
            QStringList durations;
            for (int i=1;i<record.stageDurations.size();++i)
                durations.append(tags.value(i)+"="+durationText(record.stageDurations.at(i)));
            table->setItem(row,3,new QTableWidgetItem(durations.join(" · ")));
            table->setItem(row,4,new QTableWidgetItem(batchFrameAnomalyText(record)));
            table->setItem(row,5,new QTableWidgetItem("双击定位"));
        }
    }
};

BatchAnalysisDialog::BatchAnalysisDialog(const QList<FrameRow> &rows,const QStringList &tags,QWidget *parent)
    :QDialog(parent),impl_(std::make_unique<Impl>(this,rows,tags)) {}
BatchAnalysisDialog::~BatchAnalysisDialog()=default;

} // namespace monitor
