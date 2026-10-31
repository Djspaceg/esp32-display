import XCTest

@testable import SenderProtocol

final class GeneratedReleaseCrossReadTests: XCTestCase {
    func testShippingCatalogCrossReadsWithPerRevisionValidation() throws {
        let root = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
        let catalogURL = root.appendingPathComponent("firmware-releases/manifest.json")
        let catalog = try FirmwareReleaseCatalog.read(contentsOf: catalogURL)
        for family in GeneratedBoardCatalog.requiredFamilies.sorted() {
            let entry = try XCTUnwrap(catalog.families[family])
            XCTAssertFalse(entry.revisions.isEmpty)
            XCTAssertNil(entry.latestBuild)
            for revision in entry.revisions {
                let data = try Data(contentsOf: root.appendingPathComponent(
                    "firmware-releases/\(revision.artifact)"))
                let bundle = try FirmwareBundle.read(data)
                XCTAssertEqual(bundle.targets, [family])
                XCTAssertEqual(bundle.firmwareVersion, revision.version)
                XCTAssertNil(bundle.firmwareBuild)
                XCTAssertFalse(revision.artifact.contains("+"))
                // Each shipping version carries its own release-notes.md
                // section: ten items for 1.5.0, five for 2.0.0, one for
                // 2.1.0, and two for 2.1.1.
                let noteCounts = ["1.5.0": 10, "2.0.0": 5, "2.1.0": 1, "2.1.1": 2]
                XCTAssertEqual(
                    bundle.releaseNotes?.count, noteCounts[revision.version],
                    revision.version)
                let verified = try catalog.bundle(
                    for: revision, in: entry, data: data)
                // Doom ships on the S3 8 MB and P4 families, which hold its WAD.
                if family != "s3" && family != "p4" {
                    XCTAssertNil(
                        try XCTUnwrap(verified.images.first)
                            .flashPart(role: "doom_wad"))
                } else {
                    XCTAssertEqual(
                        try XCTUnwrap(verified.images.first)
                            .flashPart(role: "doom_wad")?.byteCount,
                        4_196_020)
                }
            }
        }
    }
}
