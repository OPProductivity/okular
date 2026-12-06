/*
    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "core/action.h"
#include "core/annotations.h"
#include "core/document.h"
#include "core/form.h"
#include "core/generator.h"
#include "core/movie.h"
#include "core/observer.h"
#include "core/page.h"
#include "core/processbudget_p.h"
#include "core/sound.h"
#include "generators/fictionbook/converter.h"
#include "generators/fictionbook/document.h"
#include "part/latexrenderer.h"
#include "settings_core.h"
#include <KConfig>
#include <KConfigGroup>
#include <KZip>
#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QMimeDatabase>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <memory>
#include <poppler-link.h>
#include <tuple>

static bool writePdf(const QString &path, const QList<QByteArray> &objects)
{
    QByteArray pdf("%PDF-1.4\n");
    QList<int> offsets;
    for (int i = 0; i < objects.size(); ++i) {
        offsets.append(pdf.size());
        pdf += QByteArray::number(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const int xref = pdf.size();
    pdf += "xref\n0 " + QByteArray::number(objects.size() + 1) + "\n0000000000 65535 f \n";
    for (int offset : offsets) {
        pdf += QByteArray::number(offset).rightJustified(10, '0') + " 00000 n \n";
    }
    pdf += "trailer\n<< /Size " + QByteArray::number(objects.size() + 1) + " /Root 1 0 R >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(pdf) == pdf.size();
}
static Okular::Document::OpenResult open(Okular::Document &doc, const QString &file, const QString &mime)
{
    return doc.openDocument(file, QUrl::fromLocalFile(file), QMimeDatabase().mimeTypeForName(mime));
}
class SecurityDocumentTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        Okular::SettingsCore::instance(QStringLiteral("securitydocumenttest"));
        // Ensure these tests exercise rebuilt generators exclusively.
        QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
    }
    void latexProgrammingRejected()
    {
        GuiUtils::LatexRenderer renderer;
        for (const QString &formula : {QStringLiteral("\\input"), QStringLiteral("^^5cinput{secret}"), QStringLiteral("\\csname input\\endcsname"), QStringLiteral("\\end{eqnarray*}"), QStringLiteral("\\write18{payload}")}) {
            QString html = QStringLiteral("$$%1$$").arg(formula), output;
            const QString original = html;
            QCOMPARE(renderer.renderLatexInHtml(html, Qt::black, 12, 100, output), GuiUtils::LatexRenderer::NoError);
            QCOMPARE(html, original);
            QVERIFY(output.isEmpty());
        }
    }
    void boundedActionGraphs()
    {
        auto root = std::make_unique<Okular::ScriptAction>(Okular::JavaScript, QStringLiteral(""));
        Okular::Action *last = root.get();
        for (int i = 0; i < 20000; ++i) {
            auto next = new Okular::ScriptAction(Okular::JavaScript, QStringLiteral(""));
            last->setNextActions({next});
            last = next;
        }
        last->setNextActions({root.get()});
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, QStringLiteral(KDESRCDIR "data/simple-multipage.pdf"), QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        doc.processAction(root.get());
        root.reset(); // Iterative destruction, including a cycle back to root.
    }
    void automaticMediaGotoAndCommands()
    {
        Okular::Document doc(nullptr);
        Okular::GotoAction destination(QStringLiteral("//server/share/document.pdf"), Okular::DocumentViewport());
        doc.processAction(&destination, false);
        Okular::RenditionAction rendition(Okular::RenditionAction::Play, new Okular::Movie(QStringLiteral("http://127.0.0.1/video")), Okular::JavaScript, {});
        doc.processAction(&rendition, false);
        Okular::MovieAction unresolved(Okular::MovieAction::Play);
        doc.processAction(&unresolved, false);
    }
#ifdef OKULAR_SECURITY_SPECTRE
    void postScriptRenderUsesRequestedCanvas()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString documentPath = dir.filePath(QStringLiteral("letter.ps"));
        QFile file(documentPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        // No BoundingBox: libspectre uses Letter (612 x 792) by default.
        QVERIFY(file.write("%!PS-Adobe-3.0\n%%Pages: 1\n%%EndComments\n%%Page: 1 1\n"
                           "newpath 0 0 moveto 612 792 lineto stroke showpage\n%%EOF\n") > 0);
        file.close();

        QString program = QCoreApplication::applicationDirPath() + QStringLiteral("/okular-spectre-render");
#ifdef Q_OS_WIN
        program += QStringLiteral(".exe");
#endif
        struct RenderCase {
            QSize size;
            double scale;
        };
        const QList<RenderCase> renderCases = {
            {{612, 792}, 1.0}, {{595, 842}, 1.0}, {{650, 760}, 1.0}, {{306, 396}, 0.5},
            {{595, 842}, 0.5}, {{595, 842}, 0.75}, {{595, 842}, 1.3}, {{595, 842}, 2.0},
        };
        for (const RenderCase test : renderCases) {
            const QString outputPath = dir.filePath(QStringLiteral("page-%1x%2-%3.png").arg(test.size.width()).arg(test.size.height()).arg(test.scale));
            QProcess helper;
            helper.setProgram(program);
            helper.setArguments({documentPath,
                                 QStringLiteral("0"),
                                 QString::number(test.scale, 'g', 17),
                                 QStringLiteral("1"),
                                 QStringLiteral("4"),
                                 QStringLiteral("4"),
                                 QString::number(test.size.width()),
                                 QString::number(test.size.height()),
                                 QStringLiteral("0"),
                                 outputPath});
            QByteArray out, err;
            QCOMPARE(Okular::runBoundedHelper(helper, out, err, 10000), 0);
            const QSize renderedSize(qMin(test.size.width(), int(612 * test.scale + 0.5)), qMin(test.size.height(), int(792 * test.scale + 0.5)));
            QCOMPARE(QImage(outputPath).size(), renderedSize);
        }
        const QString changingMediaPath = dir.filePath(QStringLiteral("changing-media.ps"));
        QFile changingMedia(changingMediaPath);
        QVERIFY(changingMedia.open(QIODevice::WriteOnly));
        QVERIFY(changingMedia.write("%!PS-Adobe-3.0\n%%BoundingBox: 0 0 200 200\n%%Pages: 1\n%%EndComments\n%%Page: 1 1\n"
                                    "<< /PageSize [100 100] >> setpagedevice showpage\n%%EOF\n") > 0);
        changingMedia.close();
        const QString fixedMediaOutput = dir.filePath(QStringLiteral("fixed-media.png"));
        QProcess fixedMediaHelper;
        fixedMediaHelper.setProgram(program);
        fixedMediaHelper.setArguments({changingMediaPath, QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("1"), QStringLiteral("4"), QStringLiteral("4"), QStringLiteral("200"), QStringLiteral("200"), QStringLiteral("0"), fixedMediaOutput});
        QByteArray fixedMediaOut, fixedMediaErr;
        QCOMPARE(Okular::runBoundedHelper(fixedMediaHelper, fixedMediaOut, fixedMediaErr, 10000), 0);
        QCOMPARE(QImage(fixedMediaOutput).size(), QSize(200, 200));

        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, documentPath, QStringLiteral("application/postscript")), Okular::Document::OpenSuccess);
        Okular::DocumentObserver observer;
        doc.addObserver(&observer);
        doc.requestPixmaps({new Okular::PixmapRequest(&observer, 0, 595, 842, 1.0, 1, Okular::PixmapRequest::NoFeature)});
        QTRY_VERIFY(doc.page(0)->hasPixmap(&observer));
        doc.removeObserver(&observer);
        doc.closeDocument();
    }
    void postScriptRenderAndRecovery()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("normal.ps")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("%!PS-Adobe-3.0\n%%BoundingBox: 0 0 200 200\n%%Pages: 1\n%%EndComments\n%%Page: 1 1\n{} loop\nshowpage\n%%EOF\n");
        file.close();
        QProcess stuck;
        QString program = QCoreApplication::applicationDirPath() + QStringLiteral("/okular-spectre-render");
#ifdef Q_OS_WIN
        program += QStringLiteral(".exe");
#endif
        stuck.setProgram(program);
        stuck.setArguments({file.fileName(),
                            QStringLiteral("0"),
                            QStringLiteral("1"),
                            QStringLiteral("1"),
                            QStringLiteral("4"),
                            QStringLiteral("4"),
                            QStringLiteral("200"),
                            QStringLiteral("200"),
                            QStringLiteral("0"),
                            dir.filePath(QStringLiteral("stuck.png"))});
        QByteArray failedOutput, failedErrors;
        QCOMPARE(Okular::runBoundedHelper(stuck, failedOutput, failedErrors, 300), -1);
        QCOMPARE(stuck.state(), QProcess::NotRunning);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("%!PS-Adobe-3.0\n%%BoundingBox: 0 0 200 200\n%%Pages: 1\n%%EndComments\n%%Page: 1 1\n/Helvetica findfont 12 scalefont setfont 20 100 moveto (Normal PostScript) show showpage\n%%EOF\n");
        file.close();
        QProcess helper;
        helper.setProgram(QCoreApplication::applicationDirPath() + QStringLiteral("/okular-spectre-render")
#ifdef Q_OS_WIN
                          + QStringLiteral(".exe")
#endif
        );
        helper.setArguments({file.fileName(),
                             QStringLiteral("0"),
                             QStringLiteral("1"),
                             QStringLiteral("1"),
                             QStringLiteral("4"),
                             QStringLiteral("4"),
                             QStringLiteral("200"),
                             QStringLiteral("200"),
                             QStringLiteral("0"),
                             dir.filePath(QStringLiteral("page.png"))});
        QByteArray out, err;
        QCOMPARE(Okular::runBoundedHelper(helper, out, err, 10000), 0);
        QVERIFY(!QImage(dir.filePath(QStringLiteral("page.png"))).isNull());
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, file.fileName(), QStringLiteral("application/postscript")), Okular::Document::OpenSuccess);
        Okular::DocumentObserver observer;
        doc.addObserver(&observer);
        doc.requestPixmaps({new Okular::PixmapRequest(&observer, 0, 200, 200, 1.0, 1, Okular::PixmapRequest::NoFeature)});
        QTRY_VERIFY(doc.page(0)->hasPixmap(&observer));
        doc.removeObserver(&observer);
        doc.closeDocument();
    }
#endif
#ifdef OKULAR_SECURITY_TIFF
    void tiffAllocationBudgets()
    {
        QTemporaryDir dir;
        for (bool oversized : {false, true}) {
            QByteArray data("II");
            auto append16 = [&](quint16 value) {
                data.append(char(value));
                data.append(char(value >> 8));
            };
            auto append32 = [&](quint32 value) {
                for (int shift = 0; shift < 32; shift += 8)
                    data.append(char(value >> shift));
            };
            append16(42);
            append32(8);
            append16(9);
            const quint32 dimension = oversized ? 0xffffffffU : 1;
            for (const auto [tag, type, value] : QList<std::tuple<quint16, quint16, quint32>> {{256, 4, dimension}, {257, 4, dimension}, {258, 3, 8}, {259, 3, 1}, {262, 3, 1}, {273, 4, 122}, {277, 3, 1}, {278, 4, dimension}, {279, 4, 1}}) {
                append16(tag);
                append16(type);
                append32(1);
                append32(value);
            }
            append32(0);
            data.append(char(0));
            QFile file(dir.filePath(QStringLiteral("image.tif")));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(data);
            file.close();
            Okular::Document doc(nullptr);
            const auto result = open(doc, file.fileName(), QStringLiteral("image/tiff"));
            if (oversized) {
                QVERIFY(result != Okular::Document::OpenSuccess);
            } else {
                QCOMPARE(result, Okular::Document::OpenSuccess);
                QCOMPARE(doc.pages(), 1U);
                Okular::DocumentObserver observer;
                doc.addObserver(&observer);
                doc.requestPixmaps({new Okular::PixmapRequest(&observer, 0, 20, 20, 1.0, 1, Okular::PixmapRequest::NoFeature)});
                QTRY_VERIFY(doc.page(0)->hasPixmap(&observer));
                doc.removeObserver(&observer);
            }
        }
    }
#endif
    void calculateActionsRequireScripts()
    {
        QTemporaryDir dir;
        for (const QByteArray &action : {QByteArray("/S /URI /URI (https://example.invalid/)"), QByteArray("/S /GoToR /F (other.pdf) /D [0 /Fit]"), QByteArray("/S /Named /N /Print"), QByteArray("/S /Launch /F (other.exe)")}) {
            const QString file = dir.filePath(QStringLiteral("calculate.pdf"));
            QVERIFY(writePdf(file,
                             {"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] /CO [4 0 R] >> >>",
                              "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                              "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] >>",
                              "<< /Type /Annot /Subtype /Widget /FT /Tx /T (edit) /Rect [0 0 100 20] /P 3 0 R /AA << /C 5 0 R >> >>",
                              "<< " + action + " >>"}));
            Okular::Document doc(nullptr);
            QCOMPARE(open(doc, file, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
            doc.recalculateForms();
            QCOMPARE(static_cast<Okular::FormFieldText *>(doc.page(0)->formFields().first())->text(), QString());
        }
    }
    void nestedScriptsRetainWatchdog()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("nested.pdf"));
        QVERIFY(writePdf(file,
                         {"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] >> >>",
                          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] >>",
                          "<< /Type /Annot /Subtype /Widget /FT /Tx /T (edit) /Rect [0 0 100 20] /P 3 0 R /AA << /K << /S /JavaScript /JS (var nestedRan=true;) >> >> >>"}));
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, file, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        QElapsedTimer elapsed;
        elapsed.start();
        Okular::ScriptAction outer(Okular::JavaScript, QStringLiteral("Doc.getField('edit').value='changed'; while(true) {}"));
        doc.processAction(&outer);
        QVERIFY(elapsed.elapsed() >= 1500 && elapsed.elapsed() < 5000);
        Okular::ScriptAction verify(Okular::JavaScript, QStringLiteral("Doc.getField('edit').value = typeof nestedRan !== 'undefined' && nestedRan ? 'nested confirmed' : 'missing';"));
        doc.processAction(&verify);
        QCOMPARE(static_cast<Okular::FormFieldText *>(doc.page(0)->formFields().first())->text(), QStringLiteral("nested confirmed"));
    }
    void scriptsRemainIndependentAcrossOpenDocuments()
    {
        QTemporaryDir dir;
        const QList<QByteArray> form = {
            "<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] >> >>",
            "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] >>",
            "<< /Type /Annot /Subtype /Widget /FT /Tx /T (edit) /Rect [0 0 100 20] /P 3 0 R >>",
        };
        const auto firstFile = dir.filePath(QStringLiteral("first.pdf"));
        const auto secondFile = dir.filePath(QStringLiteral("second.pdf"));
        QVERIFY(writePdf(firstFile, form));
        QVERIFY(writePdf(secondFile, form));

        Okular::Document first(nullptr);
        Okular::Document second(nullptr);
        const auto mime = QStringLiteral("application/pdf");
        QCOMPARE(open(first, firstFile, mime), Okular::Document::OpenSuccess);
        QCOMPARE(open(second, secondFile, mime), Okular::Document::OpenSuccess);

        Okular::ScriptAction setFirst(Okular::JavaScript, QStringLiteral("Doc.getField('edit').value = 'first document';"));
        first.processAction(&setFirst);
        Okular::ScriptAction startSecond(Okular::JavaScript,
                                         QStringLiteral("var field = Doc.getField('edit');"
                                                        "var ticker = app.setInterval(\"field.value = 'interval'; app.clearInterval(ticker);\", 50);"));
        second.processAction(&startSecond);
        first.closeDocument();

        const auto *secondField = static_cast<Okular::FormFieldText *>(second.page(0)->formFields().first());
        QTRY_COMPARE(secondField->text(), QStringLiteral("interval"));
        Okular::ScriptAction finishSecond(Okular::JavaScript, QStringLiteral("app.setTimeOut(\"field.value = 'timeout';\", 20);"));
        second.processAction(&finishSecond);
        QTRY_COMPARE(secondField->text(), QStringLiteral("timeout"));
    }

    void closingRenditionOwnership()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("rendition.pdf"));
        QVERIFY(writePdf(file,
                         {"<< /Type /Catalog /Pages 2 0 R >>",
                          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] /AA << /C 5 0 R >> >>",
                          "<< /Type /Annot /Subtype /Screen /Rect [0 0 100 100] /P 3 0 R /A 5 0 R >>",
                          "<< /S /Rendition /OP 0 /AN 4 0 R /R 6 0 R >>",
                          "<< /S /MR /C 7 0 R >>",
                          "<< /S /MCD /D 8 0 R /CT (video/mp4) >>",
                          "<< /Type /Filespec /F (test.mp4) >>"}));
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, file, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        const auto *action = doc.page(0)->pageAction(Okular::Page::Closing);
        QVERIFY(action);
        QCOMPARE(action->actionType(), Okular::Action::Rendition);
        // Annotations are loaded lazily. The retained native closing action must
        // remain alive until that later resolution (the former pointer dangled).
        QVERIFY(action->nativeHandle());
        const auto *native = static_cast<const Poppler::LinkRendition *>(action->nativeHandle());
        QCOMPARE(native->action(), Poppler::LinkRendition::PlayRendition);
        QVERIFY(native->rendition());
        Okular::DocumentObserver observer;
        doc.addObserver(&observer);
        doc.requestPixmaps({new Okular::PixmapRequest(&observer, 0, 200, 200, 1.0, 1, Okular::PixmapRequest::NoFeature)});
        QTRY_VERIFY(doc.page(0)->hasPixmap(&observer));
        QVERIFY(static_cast<const Okular::RenditionAction *>(action)->annotation());
        doc.removeObserver(&observer);
        doc.closeDocument();
    }
    void signatureNullEvent()
    {
        Okular::Document doc(nullptr);
        const QString file = QStringLiteral(KDESRCDIR "data/hello_with_dummy_signature.pdf");
        QCOMPARE(open(doc, file, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        QVERIFY(!doc.page(0)->formFields().isEmpty());
        QCOMPARE(doc.page(0)->formFields().first()->type(), Okular::FormField::FormSignature);
        Okular::ScriptAction script(Okular::JavaScript, QStringLiteral("var securityNullEvent = 1;"));
        doc.processAction(&script);
        doc.closeDocument();
    }
    void emptyScriptModelsAndChoices()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("choice.pdf"));
        QVERIFY(writePdf(file,
                         {"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R] >> >>",
                          "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                          "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Annots [4 0 R] >>",
                          "<< /Type /Annot /Subtype /Widget /FT /Ch /T (empty) /Opt [] /Rect [0 0 100 20] /P 3 0 R >>"}));
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, file, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        QVERIFY(!doc.layersModel());
        QCOMPARE(doc.page(0)->formFields().first()->type(), Okular::FormField::FormChoice);
        Okular::ScriptAction script(Okular::JavaScript, QStringLiteral("Doc.getOCGs(); Doc.getNthFieldName(-1); Doc.getField('empty').getItemAt(-1); Doc.getField('empty').getItemAt(0, false);"));
        doc.processAction(&script);
        const auto *field = static_cast<const Okular::FormFieldChoice *>(doc.page(0)->formFields().first());
        const QList<int> original = field->currentChoices();
        Okular::ScriptAction sparse(Okular::JavaScript, QStringLiteral("var sparse = []; sparse.length = 4294967295; Doc.getField('empty').currentValueIndices = sparse; app.okular_popUpMenuEx(sparse);"));
        QElapsedTimer elapsed;
        elapsed.start();
        doc.processAction(&sparse);
        QVERIFY(elapsed.elapsed() < 1000);
        QCOMPARE(field->currentChoices(), original);
        doc.closeDocument();
    }
    void automaticExternalActions()
    {
        Okular::Document doc(nullptr);
        QSignalSpy blocked(&doc, &Okular::Document::error);
        Okular::BrowseAction browse(QUrl(QStringLiteral("unsafe-handler:payload")));
        doc.processAction(&browse, false);
        doc.processAction(&browse); // Deliberate custom-scheme link is rejected, too.
        QCOMPARE(blocked.size(), 1);
        for (const QString &destination : {QStringLiteral("https://example.invalid/sound"), QStringLiteral("http://127.0.0.1/sound"), QStringLiteral("file:///C:/sound"), QStringLiteral("file://server/share/sound")}) {
            Okular::SoundAction action(1.0, false, false, false, new Okular::Sound(destination));
            doc.processAction(&action, false); // Must not show consent or contact a backend.
        }
    }
    void archiveRoundTrip()
    {
        QTemporaryDir dir;
        const QString source = QStringLiteral(KDESRCDIR "data/simple-multipage.pdf");
        const QString archive = dir.filePath(QStringLiteral("roundtrip.okular"));
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, source, QStringLiteral("application/pdf")), Okular::Document::OpenSuccess);
        const unsigned int pages = doc.pages();
        QVERIFY(doc.saveDocumentArchive(archive));
        doc.closeDocument();
        QCOMPARE(doc.openDocumentArchive(archive, QUrl::fromLocalFile(archive)), Okular::Document::OpenSuccess);
        QCOMPARE(doc.pages(), pages);
        doc.closeDocument();
    }
    void archiveMetadataBudget()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("metadata.okular"));
        KZip zip(file);
        QVERIFY(zip.open(QIODevice::WriteOnly));
        QVERIFY(zip.writeFile(QStringLiteral("content.xml"), QByteArray(17 * 1024 * 1024, 'x')));
        QVERIFY(zip.close());
        Okular::Document doc(nullptr);
        QVERIFY(doc.openDocumentArchive(file, QUrl::fromLocalFile(file)) != Okular::Document::OpenSuccess);
    }
    void normalFictionBook()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("normal.fb2")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<FictionBook><body><section><p>Normal content</p><table><tr><td colspan=\"2\">Cell</td></tr></table></section></body></FictionBook>");
        file.close();
        FictionBook::Converter converter;
        std::unique_ptr<QTextDocument> document(converter.convert(file.fileName()));
        QVERIFY(document);
        QVERIFY(document->toPlainText().contains(QLatin1String("Normal content")));
    }
    void fictionBookZipDirectory()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("directory.fb2.zip"));
        KZip zip(file);
        QVERIFY(zip.open(QIODevice::WriteOnly));
        QVERIFY(zip.writeDir(QStringLiteral("payload.fb2")));
        QVERIFY(zip.close());
        FictionBook::Document document(file);
        QVERIFY(!document.open());
    }
    void fictionBookLimits_data()
    {
        QTest::addColumn<QByteArray>("xml");
        QByteArray nested("<FictionBook><body>");
        for (int i = 0; i < 150; ++i) {
            nested += "<section>";
        }
        nested += "<p>Text</p>";
        for (int i = 0; i < 150; ++i) {
            nested += "</section>";
        }
        nested += "</body></FictionBook>";
        QTest::newRow("deep") << nested;
        QTest::newRow("huge-colspan") << QByteArray("<FictionBook><body><section><table><tr><td colspan=\"2147483647\">Text</td></tr></table></section></body></FictionBook>");
    }
    void fictionBookLimits()
    {
        QFETCH(QByteArray, xml);
        QTemporaryDir dir;
        QFile file(dir.filePath(QStringLiteral("budget.fb2")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(xml);
        file.close();
        FictionBook::Converter converter;
        std::unique_ptr<QTextDocument> document(converter.convert(file.fileName()));
        QVERIFY(!document);
    }
    void epubMalformedMedia()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("media.epub"));
        KZip zip(file);
        QVERIFY(zip.open(QIODevice::WriteOnly));
        QVERIFY(zip.writeFile(QStringLiteral("mimetype"), QByteArray("application/epub+zip")));
        QVERIFY(zip.writeFile(
            QStringLiteral("META-INF/container.xml"),
            QByteArray("<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile full-path=\"book.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>")));
        QVERIFY(zip.writeFile(QStringLiteral("book.opf"),
                              QByteArray("<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"2.0\" unique-identifier=\"id\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>Test</dc:title><dc:identifier "
                                         "id=\"id\">test</dc:identifier><dc:language>en</dc:language></metadata><manifest><item id=\"chapter\" href=\"chapter.xhtml\" media-type=\"application/xhtml+xml\"/></manifest><spine><itemref "
                                         "idref=\"chapter\"/></spine></package>")));
        QVERIFY(zip.writeFile(QStringLiteral("chapter.xhtml"),
                              QByteArray("<html xmlns=\"http://www.w3.org/1999/xhtml\"><body><p><a href=\".../\">anchor</a></p><svg/><svg><image xlink:href=\"absent.png\"/></svg><video/><video><source "
                                         "src=\"absent.mp4\"/></video><pre>&lt;video&gt;&lt;/video&gt;</pre><audio/><pre>&lt;audio&gt;&lt;/audio&gt;</pre></body></html>")));
        QVERIFY(zip.close());
        Okular::Document doc(nullptr);
        QElapsedTimer elapsed;
        elapsed.start();
        QCOMPARE(open(doc, file, QStringLiteral("application/epub+zip")), Okular::Document::OpenSuccess);
        QVERIFY(elapsed.elapsed() < 5000);
        QVERIFY(doc.pages() > 0);
        doc.closeDocument();
    }
    void malformedXpsImageBrushes()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("brushes.xps"));
        KZip zip(file);
        QVERIFY(zip.open(QIODevice::WriteOnly));
        QVERIFY(zip.writeFile(QStringLiteral("_rels/.rels"), QByteArray("<Relationships><Relationship Type=\"http://schemas.microsoft.com/xps/2005/06/fixedrepresentation\" Target=\"sequence.fdseq\"/></Relationships>")));
        QVERIFY(zip.writeFile(QStringLiteral("sequence.fdseq"), QByteArray("<FixedDocumentSequence><DocumentReference Source=\"doc.fdoc\"/></FixedDocumentSequence>")));
        QVERIFY(zip.writeFile(QStringLiteral("doc.fdoc"), QByteArray("<FixedDocument><PageContent Source=\"page.fpage\"/></FixedDocument>")));
        QVERIFY(zip.writeFile(QStringLiteral("page.fpage"),
                              QByteArray("<FixedPage Width=\"200\" Height=\"200\"><Path Data=\"M 0,0 L 100,0 100,100 Z\"><Path.Fill><ImageBrush ImageSource=\"\" Viewbox=\"1,2\" Viewport=\"1,2\"/></Path.Fill></Path><Path Data=\"M 0,0 L "
                                         "100,0 100,100 Z\"><Path.Fill><ImageBrush ImageSource=\"absent/image.png\" Viewbox=\"0,0,1,1\" Viewport=\"0,0,100,100\"/></Path.Fill></Path></FixedPage>")));
        QVERIFY(zip.close());
        Okular::Document doc(nullptr);
        QCOMPARE(open(doc, file, QStringLiteral("application/vnd.ms-xpsdocument")), Okular::Document::OpenSuccess);
        Okular::DocumentObserver observer;
        doc.addObserver(&observer);
        doc.requestPixmaps({new Okular::PixmapRequest(&observer, 0, 200, 200, 1.0, 1, Okular::PixmapRequest::NoFeature)});
        QTRY_VERIFY(doc.page(0)->hasPixmap(&observer));
        doc.removeObserver(&observer);
        doc.closeDocument();
    }
    void missingXpsParts()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("missing.xps"));
        KZip zip(file);
        QVERIFY(zip.open(QIODevice::WriteOnly));
        QVERIFY(zip.writeFile(QStringLiteral("_rels/.rels"), QByteArray("<Relationships><Relationship Type=\"http://schemas.microsoft.com/xps/2005/06/fixedrepresentation\" Target=\"missing.fdseq\"/></Relationships>")));
        QVERIFY(zip.close());
        Okular::Document doc(nullptr);
        QVERIFY(open(doc, file, QStringLiteral("application/vnd.ms-xpsdocument")) != Okular::Document::OpenSuccess);
    }
};
QTEST_MAIN(SecurityDocumentTest)
#include "securitydocumenttest.moc"
