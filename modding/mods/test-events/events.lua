-- Logs the script events (native port only); changes nothing. Look for [Test: script events] in the log.
game.on("load", function()
  game.log("load: year", game.world("year"), "season", game.world("season"), "day", game.world("day"),
           "money", game.world("money"))
end)
game.on("day", function(y, s, d) game.log("new day", y, s, d) end)
game.on("hour", function(h) game.log("hour", h) end)
game.on("map", function(c, m, oc, om) game.log("map", oc, om, "->", c, m) end)
game.on("talk", function(who, item)
  game.log("talking to character", who, "holding item", item, "- affection", game.affection(who))
end)
