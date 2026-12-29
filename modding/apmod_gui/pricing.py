"""What the game would ask for something in a shop. Its prices follow the shipping price: food, crops and
animal goods cost twice as much, seeds, saplings, tools and cameras 1.2 times, and a recipe costs 80% of
what its dish ships for, each rounded up to 10 G; the phone shops hold twice that. Which rule a shop's tab
follows is read from the game's own stock, so a tab without one gets no suggestion. No Qt."""

RULES = [(2.0, "twice"), (1.2, "1.2 times"), (0.8, "80% of")]


def price(ship, factor, phone=1):
    return -(-round(ship * factor * 10) // 100) * 10 * phone


def tab_rule(pairs):
    """(factor, words, phone) that nearly all of a tab's (shipping price, shop price) pairs follow, or None."""
    pairs = [(s, p) for s, p in pairs if s > 0]
    if len(pairs) < 3:
        return None
    best = max(((sum(p == price(s, f, ph) for s, p in pairs), -ph, -k) for k, (f, _) in enumerate(RULES)
                for ph in (1, 2)))
    if best[0] < 0.9 * len(pairs):
        return None
    factor, words = RULES[-best[2]]
    return factor, words, -best[1]


def explain(ship, rule, recipe):
    factor, words, phone = rule
    of = "its dish's shipping price" if recipe else "its shipping price"
    return f"{words} {of} of {ship:,} G" + (", doubled for the phone" if phone == 2 else "")
