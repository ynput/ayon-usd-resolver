import json

from pxr import Ar
from usdAssetResolver import AyonUsdResolver


def _resolve_with_context(resolver, context, asset_path) -> str:
    with Ar.ResolverContextBinder(Ar.ResolverContext(context)):
        return str(resolver.Resolve(asset_path))


def test_current_context_mapping_hit(tmp_path) -> None:
    resolver = Ar.GetUnderlyingResolver()
    source = "current-context.usda"
    target = tmp_path / "current-target.usda"

    context = AyonUsdResolver.ResolverContext()
    context.AddMappingPair(source, str(target))

    assert _resolve_with_context(resolver, context, source) == str(target)


def test_fallback_context_mapping_hit(tmp_path) -> None:
    resolver = Ar.GetUnderlyingResolver()
    connected_context = resolver.GetConnectedContext()
    connected_context.ClearMappingPairs()

    source = "fallback-context.usda"
    target = tmp_path / "fallback-target.usda"
    connected_context.AddMappingPair(source, str(target))

    try:
        assert str(resolver.Resolve(source)) == str(target)
    finally:
        connected_context.ClearMappingPairs()


def test_current_context_takes_precedence_over_fallback(tmp_path) -> None:
    resolver = Ar.GetUnderlyingResolver()
    connected_context = resolver.GetConnectedContext()
    connected_context.ClearMappingPairs()

    source = "precedence.usda"
    fallback_target = tmp_path / "fallback-target.usda"
    current_target = tmp_path / "current-target.usda"
    connected_context.AddMappingPair(source, str(fallback_target))

    current_context = AyonUsdResolver.ResolverContext()
    current_context.AddMappingPair(source, str(current_target))

    try:
        assert _resolve_with_context(resolver, current_context, source) == str(
            current_target
        )
        assert str(resolver.Resolve(source)) == str(current_target)
    finally:
        connected_context.ClearMappingPairs()


def test_missing_mapping_falls_through_to_normal_path_resolution(
    tmp_path,
) -> None:
    resolver = Ar.GetUnderlyingResolver()
    connected_context = resolver.GetConnectedContext()
    connected_context.ClearMappingPairs()
    connected_context.AddMappingPair(
        "different-source.usda", str(tmp_path / "mapped.usda")
    )

    missing_path = tmp_path / "not-mapped.usda"
    try:
        assert str(resolver.Resolve(str(missing_path))) == str(missing_path)
    finally:
        connected_context.ClearMappingPairs()


def test_mapping_refresh_add_remove_and_clear(tmp_path) -> None:
    mapping_file = tmp_path / "mapping.json"
    first_source = "first.usda"
    first_target = str(tmp_path / "first-target.usda")
    second_source = "second.usda"
    second_target = str(tmp_path / "second-target.usda")

    mapping_file.write_text(
        json.dumps({"mappingPairs": {first_source: first_target}}),
        encoding="utf-8",
    )
    context = AyonUsdResolver.ResolverContext(str(mapping_file))
    assert dict(context.GetMappingPairs()) == {first_source: first_target}

    context.AddMappingPair(second_source, second_target)
    assert dict(context.GetMappingPairs()) == {
        first_source: first_target,
        second_source: second_target,
    }

    context.RemoveMappingByKey(second_source)
    assert dict(context.GetMappingPairs()) == {first_source: first_target}

    context.AddMappingPair(second_source, second_target)
    context.RemoveMappingByValue(first_target)
    assert dict(context.GetMappingPairs()) == {second_source: second_target}

    mapping_file.write_text(
        json.dumps({"mappingPairs": {first_source: "refreshed-target.usda"}}),
        encoding="utf-8",
    )
    context.RefreshFromMappingFilePath()
    assert dict(context.GetMappingPairs()) == {
        first_source: "refreshed-target.usda"
    }

    context.ClearMappingPairs()
    assert dict(context.GetMappingPairs()) == {}
