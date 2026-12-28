#include "watch_chart.h"

#include <QApplication>
#include <QDir>
#include <QTest>
#include <cmath>
#include <limits>

using namespace monitor;

#define CHECK(expr) do { if (!(expr)) { qCritical() << #expr << "failed at" << __LINE__; return 1; } } while(false)

namespace {
bool inkIn(const QImage &image, QRect box)
{
    for (int y=box.top();y<=box.bottom();++y)
        for (int x=box.left();x<=box.right();++x) {
            const auto c=image.pixelColor(x,y);
            if (c.green()>165 && c.red()<75 && c.blue()<155) return true;
        }
    return false;
}
}

int main(int argc,char **argv)
{
    QApplication app(argc,argv);
    WatchChart chart;
    chart.resize(800,380);
    QPalette palette;
    palette.setColor(QPalette::Window,QColor("#0d141c"));
    palette.setColor(QPalette::Base,QColor("#131e29"));
    palette.setColor(QPalette::Text,QColor("#e7eef8"));
    palette.setColor(QPalette::Mid,QColor("#324458"));
    palette.setColor(QPalette::PlaceholderText,QColor("#a8bbcf"));
    chart.setPalette(palette);
    chart.show();
    app.processEvents();
    const auto image = [&] { return chart.grab().toImage().scaled(chart.size()); };
    const auto save = [&](const char *file) {
        auto path=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        return path.isEmpty() || image().save(QDir(path).filePath(file));
    };
    constexpr double gap=std::numeric_limits<double>::quiet_NaN();
    constexpr qint64 origin=8593000036000;
    const QColor green("#00f580");

    // Samples only occupy the last half second. A NaN creates a real gap,
    // and the outlier before the viewport must not affect the displayed scale.
    chart.setData({{"gain",green,{{origin-10,1e24},{origin+500000,1},{origin+580000,0},
                                  {origin+640000,gap},{origin+950000,0},{origin+1000000,1}}}},1000);
    auto frame=image();
    CHECK(inkIn(frame,{417,21,24,30}));
    CHECK(inkIn(frame,{752,20,36,40}));
    CHECK(!inkIn(frame,{140,20,255,320}));
    CHECK(!inkIn(frame,{500,20,210,320}));
    CHECK(save("watch-chart-gap.png"));

    // The extrema of a one-sample positive and negative pulse land within
    // one screen pixel. Both must remain visible after decimation.
    WatchTrace spikes{"pulse",green,{}};
    for (int i=0;i<=10000;++i)
        spikes.points.append({origin+i*10000,i==4501 ? 2. : i==4502 ? -2. : 0.});
    chart.setData({spikes},100000);
    frame=image();
    CHECK(inkIn(frame,{388,28,12,24}));
    CHECK(inkIn(frame,{388,305,12,26}));

    // These pairs round to the same double. Each isolated, one-count
    // excursion must nevertheless span the plot on its own integer scale.
    const auto integer=[](qint64 us,QString exact) {
        return WatchPoint{us,exact.toDouble(),exact};
    };
    const QString top="18446744073709551615", prev="18446744073709551614";
    const QString bottom="-9223372036854775808", next="-9223372036854775807";
    CHECK(top.toDouble()==prev.toDouble() && bottom.toDouble()==next.toDouble());
    QList<WatchTrace> big={
        {"positive",green,{integer(0,"7"),{1,gap},integer(100001,prev),
                           integer(500001,top),integer(1000001,prev)}},
        {"negative",green,{integer(1,next),integer(500001,bottom),integer(1000001,next)}}};
    chart.setData(big,1000);
    frame=image();
    CHECK(inkIn(frame,{420,30,18,22}));
    CHECK(inkIn(frame,{420,325,18,22}));
    CHECK(save("watch-chart-integers.png"));
    // With a shared absolute axis, replacing a value by its double twin
    // only changes the cursor text. Compare the actual painted readout.
    chart.setStacked(false);
    const auto noCursor=image();
    QTest::mouseMove(&chart,{330,125});
    frame=image();
    CHECK(frame!=noCursor);
    CHECK(save("watch-chart-integer-cursor.png"));
    big[0].points[3].exact=prev;
    chart.setData(big,1000);
    CHECK(frame!=image());
    QEvent hideCursor(QEvent::Leave);
    QApplication::sendEvent(&chart,&hideCursor);
    CHECK(noCursor==image());
    chart.setStacked(true);

    QList<WatchTrace> traces = {{"radar::g_motion.pitch",QColor("#469eff"),{}},
                                {"adc.peak",QColor("#10cbbb"),{}},
                                {"frames",QColor("#ffb54a"),{}}};
    for (int i=0;i<=1000;++i) {
        const auto time=origin+i*10000;
        traces[0].points.append({time,std::sin(.034*i)});
        traces[1].points.append({time,600+std::cos(.108*i)*130});
        traces[2].points.append({time,double(15+i/50)});
    }
    chart.setData(traces,10000);
    CHECK(chart.stacked());
    CHECK(save("watch-chart-stacked.png"));
    const auto stacked=image();
    QTest::mouseMove(&chart,{340,150});
    CHECK(stacked!=image());
    CHECK(save("watch-chart-hover.png"));
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&chart,&leave);
    CHECK(stacked==image());
    chart.setStacked(false);
    CHECK(stacked!=image());
    CHECK(save("watch-chart-overlay.png"));

    // Both constant and extreme finite ranges must render without NaN coordinates.
    const double max=std::numeric_limits<double>::max();
    chart.setStacked(true);
    traces.append({"temperature",green,{{0,15},{1000000,15}}});
    traces.append({"error",green,{{0,-max},{1000000,max}}});
    traces.append({"missing",green,{{0,gap},{1000000,gap}}});
    traces.append({"single",green,{{1000000,1}}});
    traces.append({"other",green,{{0,1e-300},{1000000,1.5e-300}}});
    for (int i=0;i<3;++i) traces[i].points={{0,0.},{1000000,1.}};
    chart.resize(440,244);
    chart.setData(traces,1000);
    CHECK(!image().isNull());
    CHECK(save("watch-chart-compact.png"));
    chart.setPalette(app.palette());
    CHECK(save("watch-chart-light.png"));

    // A/B clicks use the same device-time axis as the replay dialog. The
    // right button (and Shift+left) selects the B cursor without changing
    // the selected sample time.
    chart.resize(800,380);
    chart.setData({{"cursor",green,{{0,0.},{500000,1.},{1000000,2.}}}},1000);
    chart.setViewport(1000000);
    qint64 selected=-1;
    int cursor=-1;
    chart.selectTime=[&](qint64 us,int which) { selected=us; cursor=which; };
    QTest::mouseClick(&chart,Qt::LeftButton,Qt::NoModifier,QPoint(429,180));
    CHECK(selected==500000 && cursor==0);
    selected=cursor=-1;
    QTest::mouseClick(&chart,Qt::RightButton,Qt::NoModifier,QPoint(603,180));
    CHECK(selected==750000 && cursor==1);
    selected=cursor=-1;
    QTest::mouseClick(&chart,Qt::LeftButton,Qt::ShiftModifier,QPoint(429,180));
    CHECK(selected==500000 && cursor==1);
    return 0;
}
