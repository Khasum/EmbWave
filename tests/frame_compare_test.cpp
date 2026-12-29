#include "frame_compare.h"

#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"frame compare assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

int main() {
    const QStringList tags{"ingress","decode","egress"};
    FrameRow base;
    base.id=101;
    base.hits={{{1,1000}},{{2,1100}},{{3,1250}}};
    FrameRow other;
    other.id=202;
    other.hits={{{4,2000}},{{5,2150}},{{6,2330}}};
    const auto result=compareFrames(tags,base,other,0);
    CHECK(result.issue==FrameCompareIssue::None);
    CHECK(result.valid());
    CHECK(result.stages.size()==3);
    CHECK(result.stages.at(1).baseOffsetNs==100);
    CHECK(result.stages.at(1).otherOffsetNs==150);
    CHECK(result.stages.at(1).offsetDeltaNs==50);
    CHECK(result.stages.at(1).baseDurationNs==100);
    CHECK(result.stages.at(1).otherDurationNs==150);
    CHECK(result.stages.at(1).durationDeltaNs==50);
    CHECK(result.stages.at(2).offsetDeltaNs==80);
    CHECK(result.stages.at(2).durationDeltaNs==30);

    const QStringList t09Tags{"A","B","C","D"};
    FrameRow t09Base;
    t09Base.id=18425;
    t09Base.hits={{{1,1}},{{2,32001}},{{3,87001}},{{4,102001}}};
    FrameRow t09Other;
    t09Other.id=18426;
    t09Other.hits={{{5,2}},{{6,32002}},{{7,118002}},{{8,133002}}};
    const auto t09=compareFrames(t09Tags,t09Base,t09Other,0);
    CHECK(t09.valid());
    CHECK(t09.stages.at(1).baseDurationNs==32000 && t09.stages.at(1).otherDurationNs==32000);
    CHECK(t09.stages.at(2).baseDurationNs==55000 && t09.stages.at(2).otherDurationNs==86000);
    CHECK(t09.stages.at(2).durationDeltaNs==31000);
    CHECK(t09.stages.at(3).baseDurationNs==15000 && t09.stages.at(3).otherDurationNs==15000);
    CHECK(t09.stages.at(3).offsetDeltaNs==31000);
    const auto laterZero=compareFrames(tags,base,other,1);
    CHECK(laterZero.issue==FrameCompareIssue::None && laterZero.valid());
    CHECK(laterZero.stages.at(0).baseOffsetNs==-100);
    CHECK(laterZero.stages.at(0).otherOffsetNs==-150);
    CHECK(laterZero.stages.at(0).offsetDeltaNs==-50);

    auto missing=other;
    missing.hits[1].clear();
    const auto missingResult=compareFrames(tags,base,missing,0);
    CHECK(missingResult.issue==FrameCompareIssue::None);
    CHECK(missingResult.stages.at(1).issue==StageCompareIssue::MissingOther);
    CHECK(!missingResult.stages.at(1).otherOffsetNs);
    CHECK(!missingResult.valid());

    auto missingZero=base;
    missingZero.hits[0].clear();
    const auto missingZeroResult=compareFrames(tags,missingZero,other,0);
    CHECK(missingZeroResult.issue==FrameCompareIssue::ZeroMissing);
    CHECK(missingZeroResult.stages.size()==3);
    CHECK(missingZeroResult.stages.at(2).durationDeltaNs==30);
    CHECK(!missingZeroResult.stages.at(1).baseOffsetNs &&
          missingZeroResult.stages.at(1).otherOffsetNs==150);

    auto ambiguousZero=base;
    ambiguousZero.hits[0].append({9,1001});
    const auto ambiguousZeroResult=compareFrames(tags,ambiguousZero,other,0);
    CHECK(ambiguousZeroResult.issue==FrameCompareIssue::ZeroAmbiguous &&
          ambiguousZeroResult.stages.size()==3);

    auto ambiguous=other;
    ambiguous.hits[0].append({7,2001});
    CHECK(compareFrames(tags,base,ambiguous,0).issue==FrameCompareIssue::ZeroAmbiguous);
    CHECK(compareFrames(tags,base,other,8).issue==FrameCompareIssue::ZeroMissing);
    auto shape=other;
    shape.hits.removeLast();
    CHECK(compareFrames(tags,base,shape,0).issue==FrameCompareIssue::ShapeMismatch);
    auto reversed=other;
    reversed.hits[1].front().ns=1900;
    const auto reversedResult=compareFrames(tags,base,reversed,0);
    CHECK(reversedResult.stages.at(1).issue==StageCompareIssue::ReversedOther);

    const QList<VariableSample> valuesA{
        {"temperature","double","C","v1","10.5",true},
        {"count","uint64","items","v1","100",true},
        {"missing_here","int","","v1","7",true}};
    const QList<VariableSample> valuesB{
        {"temperature","double","C","v1","12.0",true},
        {"count","uint64","items","v1","110",true},
        {"missing_there","int","","v1","8",true}};
    const auto variables=compareVariables(valuesA,valuesB);
    CHECK(variables.size()==4);
    CHECK(variables.at(0).issue==VariableCompareIssue::None);
    CHECK(variables.at(0).numericDelta && qFuzzyCompare(*variables.at(0).numericDelta,1.5));
    CHECK(variables.at(0).delta=="1.5");
    CHECK(variables.at(1).delta=="10");
    CHECK(variables.at(2).issue==VariableCompareIssue::MissingOther);
    CHECK(variables.at(3).issue==VariableCompareIssue::MissingBase);
    const QList<VariableSample> wideA{{"counter","uint64","","v1","18446744073709551615",true}};
    const QList<VariableSample> wideB{{"counter","uint64","","v1","18446744073709551614",true}};
    const auto wide=compareVariables(wideA,wideB).first();
    CHECK(wide.issue==VariableCompareIssue::None && wide.delta=="-1");

    auto incompatible=valuesB;
    incompatible[0].unit="K";
    CHECK(compareVariables(valuesA,incompatible).at(0).issue==VariableCompareIssue::IncompatibleUnit);
    incompatible[0].unit="C";
    incompatible[0].type="float";
    CHECK(compareVariables(valuesA,incompatible).at(0).issue==VariableCompareIssue::IncompatibleType);
    incompatible[0].type="double";
    incompatible[0].version="v2";
    CHECK(compareVariables(valuesA,incompatible).at(0).issue==VariableCompareIssue::IncompatibleVersion);
    incompatible[0].version="v1";
    incompatible[0].value="idle";
    CHECK(compareVariables(valuesA,incompatible).at(0).issue==VariableCompareIssue::NonNumeric);
    const QList<VariableSample> duplicate{{"x","int","","v1","1",true},{"x","int","","v1","2",true}};
    CHECK(compareVariables(duplicate,valuesB).first().issue==VariableCompareIssue::AmbiguousBase);
    CHECK(frameCompareIssueText(FrameCompareIssue::ZeroMissing).contains("零点"));
    CHECK(variableCompareIssueText(VariableCompareIssue::IncompatibleType).contains("类型"));
    return 0;
}
